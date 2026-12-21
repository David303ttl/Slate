/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "editor_ui.h"
#include "wavetable_format.h"

#include "imgui.h"
#include "modulation_routes.h"
#include "preset_bindings.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <iterator>
#include <map>
#include <string>
#include <tuple>
#include <utility>

namespace slate_editor {
namespace {

// Layout in pixels at the default 13 px font.
constexpr float kValueFieldWidth = 88.0f;
constexpr float kMinControlWidth = 183.0f;  // Slider, item spacing and value field.
constexpr float kEngineFieldWidth = 120.0f;
constexpr float kSearchFieldWidth = 160.0f;
constexpr float kNameFieldWidth = 180.0f;
constexpr float kNumberFieldWidth = 100.0f;
constexpr float kDialogButtonWidth = 120.0f;
constexpr float kMinTableHeight = 120.0f;

constexpr ImVec4 rgb(uint32_t value, float alpha = 1.0f) {
    return ImVec4(static_cast<float>((value >> 16) & 0xFFu) / 255.0f,
                  static_cast<float>((value >> 8) & 0xFFu) / 255.0f,
                  static_cast<float>(value & 0xFFu) / 255.0f, alpha);
}

constexpr ImVec4 kText = rgb(0xD9DEE6);
constexpr ImVec4 kTextDim = rgb(0x818A97);
constexpr ImVec4 kBackground = rgb(kEditorBackgroundRgb);
constexpr ImVec4 kSurface = rgb(0x1E2127);
constexpr ImVec4 kRaised = rgb(0x292E37);
constexpr ImVec4 kHover = rgb(0x353C48);
constexpr ImVec4 kPressed = rgb(0x424A59);
constexpr ImVec4 kBorder = rgb(0x343A45);
constexpr ImVec4 kAccent = rgb(0xE88B2C);
constexpr ImVec4 kAccentBright = rgb(0xF7A54E);
constexpr ImVec4 kGood = rgb(0x45CC66);
constexpr ImVec4 kWarn = rgb(0xE0AC3A);
constexpr ImVec4 kBad = rgb(0xF05A50);
constexpr ImVec4 kNone = rgb(0x000000, 0.0f);

constexpr const char* kSectionTitles[] = {
    "Sound", "Envelopes", "Modulation", "MIDI", "System", "Performance", "Sequencer", "Tools"
};
static_assert(std::size(kSectionTitles) == SLATE_PARAMETER_SECTION_TOOLS + 1, "One title per panel section");

constexpr uint32_t section_bit(int section) { return 1u << section; }
constexpr uint32_t kTimbreSections = section_bit(SLATE_PARAMETER_SECTION_SOUND) | section_bit(SLATE_PARAMETER_SECTION_ENV) |
                                     section_bit(SLATE_PARAMETER_SECTION_MOD) | section_bit(SLATE_PARAMETER_SECTION_PERF);
constexpr uint32_t kSequencerSections = section_bit(SLATE_PARAMETER_SECTION_SEQ);
constexpr uint32_t kSystemSections = section_bit(SLATE_PARAMETER_SECTION_MIDI) | section_bit(SLATE_PARAMETER_SECTION_SYSTEM) |
                                     section_bit(SLATE_PARAMETER_SECTION_TOOLS);


constexpr size_t kMidiDirectionCount = 2u * std::size(slate::preset::midi_ports);
constexpr int kSectionRankStride = 10;  // Leaves ranks for the FM operator members between Sound and Envelopes.

std::string format(const char* pattern, ...) {
    char text[160]{};
    va_list args;
    va_start(args, pattern);
    std::vsnprintf(text, sizeof(text), pattern, args);
    va_end(args);
    return text;
}

std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

float text_width(const char* text) { return ImGui::CalcTextSize(text, nullptr, true).x; }

float labelled_width(const char* label, float field) {
    return field + ImGui::GetStyle().ItemInnerSpacing.x + text_width(label);
}

/* Keeps the next item on the current row when it fits, otherwise lets it wrap. */
void flow(float width) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) ImGui::SameLine();
}

void colored_text(const std::string& text, const ImVec4& color) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

/* Dim detail that follows the current row when it fits. */
void flow_note(const std::string& text) {
    flow(text_width(text.c_str()));
    colored_text(text, kTextDim);
}

bool flow_button(const char* label, bool enabled = true) {
    flow(text_width(label) + ImGui::GetStyle().FramePadding.x * 2.0f);
    ImGui::BeginDisabled(!enabled);
    const bool clicked = ImGui::Button(label);
    ImGui::EndDisabled();
    return clicked;
}

/* Bordered, titled surface sized to its content. Always pair with ImGui::EndChild(). */
bool begin_card(const char* id, const std::string& title) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kSurface);
    const bool open = ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleColor();
    if (open) {
        ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
        ImGui::SeparatorText(title.c_str());
        ImGui::PopStyleColor();
    }
    return open;
}

struct Column {
    const char* name;
    bool stretch;
};

/* Scrolling list filling the remaining height, with a frozen header row. */
bool begin_list(const char* id, std::initializer_list<Column> columns) {
    const ImVec2 size(0.0f, std::max(ImGui::GetContentRegionAvail().y, kMinTableHeight));
    if (!ImGui::BeginTable(id, static_cast<int>(columns.size()),
                           ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, size))
        return false;
    ImGui::TableSetupScrollFreeze(0, 1);
    for (const auto& column : columns)
        ImGui::TableSetupColumn(column.name, column.stretch ? ImGuiTableColumnFlags_WidthStretch
                                                            : ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow();
    return true;
}

void cell(const std::string& text) {
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(text.c_str());
}

std::string page_title(uint16_t page, uint8_t member) {
    if (page >= SLATE_PARAMETER_PAGE_COUNT) return "OTHER";
    std::string title = slate_parameter_pages[page].label;
    if (const auto mark = title.find('#'); mark != std::string::npos) title.replace(mark, 1u, std::to_string(member));
    return title;
}

/* Generated choice index of an enum parameter's token, or -1. */
int32_t choice_index(uint32_t parameter, const std::string& token) {
    const auto& descriptor = slate_parameters[parameter];
    for (size_t index = 0u; index < descriptor.choice_count; ++index)
        if (token == descriptor.choices[index].name) return static_cast<int32_t>(index);
    return -1;
}

/* Last read value of a timbre's parameter, or null. */
const ScalarWireValue* stored(const CatalogModel& catalog, const DeviceSnapshot& snapshot, uint16_t parameter,
                              uint8_t timbre) {
    const CatalogParam* param = catalog.find_by_name(slate_parameters[parameter].name);
    if (param == nullptr) return nullptr;
    const auto found = snapshot.values.find({target_of(*param, timbre), param->address});
    return found == snapshot.values.end() ? nullptr : &found->second;
}

int32_t stored_choice(const CatalogModel& catalog, const DeviceSnapshot& snapshot, uint16_t parameter,
                      uint8_t timbre, int32_t unread) {
    const ScalarWireValue* value = stored(catalog, snapshot, parameter, timbre);
    const int32_t index = value == nullptr ? -1 : choice_index(parameter, value->as_token());
    return index < 0 ? unread : index;
}

const slate::FmAlgorithm* selected_fm_algorithm(const CatalogModel& catalog, const DeviceSnapshot& snapshot,
                                                uint8_t timbre) {
    return slate::fm_algorithm_choice(
        stored_choice(catalog, snapshot, SLATE_PARAMETER_ENGINE_FM_ALGORITHM, timbre, -1));
}

/* One mod route row as the firmware's route rules read it. */
struct RouteRow {
    uint8_t engine_mask;
    int32_t source;
    int32_t destination;
    const slate::FmAlgorithm* algorithm;

    bool valid() const {
        return slate::modulation_route_available_for_algorithm(engine_mask, source, destination, algorithm);
    }
};

RouteRow route_row(const CatalogModel& catalog, const DeviceSnapshot& snapshot, uint32_t route, uint8_t timbre) {
    return {generated_engine_mask(snapshot.live.timbre[timbre].active_engine),
            stored_choice(catalog, snapshot, slate_modulation_route_source_parameters[route], timbre,
                          static_cast<int32_t>(SLATE_MODULATION_SOURCE_COUNT)),
            stored_choice(catalog, snapshot, slate_modulation_route_destination_parameters[route], timbre,
                          static_cast<int32_t>(SLATE_MODULATION_DESTINATION_COUNT)),
            selected_fm_algorithm(catalog, snapshot, timbre)};
}

struct Control {
    const CatalogParam* param;
    std::string label;
    uint8_t slot;
};

/* One panel page. A card without controls is a full-width matrix drawn for its page. */
struct Card {
    uint16_t page{SLATE_PARAMETER_PAGE_COUNT};
    uint8_t section{};
    int8_t timbre{-1};  // Fixed timbre on a device-wide tab, otherwise the tab's timbre.
    std::string title;
    std::string group;
    std::vector<Control> controls;
};

bool drawn_outside_cards(uint32_t index) {
    if (index == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE) return true;
    for (uint32_t route = 0u; route < SLATE_MODULATION_ROUTE_COUNT; ++route)
        if (index == slate_modulation_route_source_parameters[route] ||
            index == slate_modulation_route_destination_parameters[route] ||
            index == slate_modulation_route_depth_parameters[route])
            return true;
    for (const auto& port : slate::preset::midi_ports)
        if (index == port.rx.groups || index == port.tx.groups) return true;
    return false;
}

/* Groups every scalar control by its generated panel page, in panel order, FM operators after Sound. */
std::vector<Card> build_cards(const CatalogModel& catalog) {
    using Order = std::tuple<int, int, int, int, int>;  // Group rank, section, page order, page, timbre.
    std::map<Order, Card> cards;
    const auto card_at = [&cards](uint16_t page, uint8_t section, uint8_t member, int timbre) -> Card& {
        const bool known = page < SLATE_PARAMETER_PAGE_COUNT;
        const int rank = member != 0u ? member : section * kSectionRankStride;
        Card& card = cards[{rank, section, known ? slate_parameter_pages[page].order : UINT8_MAX, page, timbre}];
        if (card.title.empty()) {
            card.page = page;
            card.section = section;
            card.timbre = static_cast<int8_t>(timbre);
            card.title = page_title(page, member) + (timbre < 0 ? "" : timbre == 0 ? " A" : " B");
            card.group = member != 0u ? page_title(SLATE_PARAMETER_PAGE_SOUND_FM_OP, member) : kSectionTitles[section];
        }
        return card;
    };

    for (const auto& param : catalog.all_params()) {
        if (param.is_indexed() || drawn_outside_cards(param.parameter_index)) continue;
        const auto& descriptor = slate_parameters[param.parameter_index];
        uint16_t page = SLATE_PARAMETER_PAGE_COUNT;
        uint8_t member = 0u;
        uint8_t slot = 0u;
        std::string label = param.label;
        const auto* steps_end = slate_modulation_sequence_step_parameters + SLATE_MODULATION_SEQUENCE_STEP_COUNT;
        const auto* step = std::find(slate_modulation_sequence_step_parameters, steps_end, param.parameter_index);
        if (descriptor.ui_count != 0u) {
            page = descriptor.ui[0].page_index;
            member = descriptor.ui[0].member;
            slot = descriptor.ui[0].slot;
        } else if (step != steps_end) {
            page = SLATE_PARAMETER_PAGE_MOD_STEPS;
            slot = static_cast<uint8_t>(step - slate_modulation_sequence_step_parameters);
            label += " " + std::to_string(slot + 1u);
        } else if (slate::is_fm_route_parameter(static_cast<uint16_t>(param.parameter_index))) {
            page = SLATE_PARAMETER_PAGE_SOUND_FM_ROUTES;
        }
        if (member != 0u) {
            // The operator group and card titles already name the operator.
            const std::string prefix = page_title(SLATE_PARAMETER_PAGE_SOUND_FM_OP, member) + " ";
            if (label.rfind(prefix, 0u) == 0u) {
                label.erase(0u, prefix.size());
                label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
            }
        }
        const uint8_t section = page < SLATE_PARAMETER_PAGE_COUNT ? slate_parameter_pages[page].section
            : param.scope == ParamScope::timbre || param.scope == ParamScope::performance
                ? static_cast<uint8_t>(SLATE_PARAMETER_SECTION_PERF)
                : static_cast<uint8_t>(SLATE_PARAMETER_SECTION_SYSTEM);
        const bool per_timbre = param.scope == ParamScope::device_timbre &&
                                (section_bit(section) & kSystemSections) != 0u;
        for (int copy = 0; copy < (per_timbre ? 2 : 1); ++copy)
            card_at(page, section, member, per_timbre ? copy : -1).controls.push_back({&param, label, slot});
    }
    for (const uint16_t page : {static_cast<uint16_t>(SLATE_PARAMETER_PAGE_MOD_ROUTES),
                                static_cast<uint16_t>(SLATE_PARAMETER_PAGE_MIDI_FILTERS)})
        card_at(page, slate_parameter_pages[page].section, 0u, -1);

    std::vector<Card> ordered;
    ordered.reserve(cards.size());
    for (auto& [order, card] : cards) {
        std::stable_sort(card.controls.begin(), card.controls.end(),
                         [](const Control& a, const Control& b) { return a.slot < b.slot; });
        ordered.push_back(std::move(card));
    }
    return ordered;
}

} // namespace

void apply_editor_theme(ImGuiStyle& style) {
    style = ImGuiStyle();
    style.WindowRounding = 0.0f;
    style.WindowBorderSize = 0.0f;
    style.ChildRounding = 5.0f;
    style.PopupRounding = 5.0f;
    style.FrameRounding = 3.0f;
    style.GrabRounding = 3.0f;
    style.TabRounding = 3.0f;
    style.ScrollbarRounding = 4.0f;
    style.FramePadding = ImVec2(6.0f, 3.0f);
    style.ItemSpacing = ImVec2(7.0f, 5.0f);

    const std::pair<ImGuiCol, ImVec4> palette[] = {
        {ImGuiCol_Text, kText}, {ImGuiCol_TextDisabled, kTextDim},
        {ImGuiCol_WindowBg, kBackground}, {ImGuiCol_ChildBg, kNone}, {ImGuiCol_PopupBg, kSurface},
        {ImGuiCol_Border, kBorder}, {ImGuiCol_BorderShadow, kNone},
        {ImGuiCol_FrameBg, kRaised}, {ImGuiCol_FrameBgHovered, kHover}, {ImGuiCol_FrameBgActive, kPressed},
        {ImGuiCol_TitleBg, kSurface}, {ImGuiCol_TitleBgActive, kRaised}, {ImGuiCol_TitleBgCollapsed, kSurface},
        {ImGuiCol_MenuBarBg, kSurface},
        {ImGuiCol_ScrollbarBg, kBackground}, {ImGuiCol_ScrollbarGrab, kHover},
        {ImGuiCol_ScrollbarGrabHovered, kPressed}, {ImGuiCol_ScrollbarGrabActive, kAccent},
        {ImGuiCol_CheckMark, kAccent}, {ImGuiCol_SliderGrab, kAccent}, {ImGuiCol_SliderGrabActive, kAccentBright},
        {ImGuiCol_Button, kRaised}, {ImGuiCol_ButtonHovered, kHover}, {ImGuiCol_ButtonActive, kPressed},
        {ImGuiCol_Header, kRaised}, {ImGuiCol_HeaderHovered, kHover}, {ImGuiCol_HeaderActive, kPressed},
        {ImGuiCol_Separator, kBorder}, {ImGuiCol_SeparatorHovered, kAccent},
        {ImGuiCol_SeparatorActive, kAccentBright},
        {ImGuiCol_ResizeGrip, kNone}, {ImGuiCol_ResizeGripHovered, kHover}, {ImGuiCol_ResizeGripActive, kAccent},
        {ImGuiCol_TabHovered, kHover}, {ImGuiCol_Tab, kSurface}, {ImGuiCol_TabSelected, kRaised},
        {ImGuiCol_TabSelectedOverline, kAccent}, {ImGuiCol_TabDimmed, kSurface},
        {ImGuiCol_TabDimmedSelected, kRaised}, {ImGuiCol_TabDimmedSelectedOverline, kBorder},
        {ImGuiCol_PlotLines, kAccent}, {ImGuiCol_PlotLinesHovered, kAccentBright},
        {ImGuiCol_PlotHistogram, kAccent}, {ImGuiCol_PlotHistogramHovered, kAccentBright},
        {ImGuiCol_TableHeaderBg, kRaised}, {ImGuiCol_TableBorderStrong, kBorder},
        {ImGuiCol_TableBorderLight, kRaised}, {ImGuiCol_TableRowBg, kNone},
        {ImGuiCol_TableRowBgAlt, rgb(0xFFFFFF, 0.03f)},
        {ImGuiCol_TextLink, kAccent}, {ImGuiCol_TextSelectedBg, rgb(0xE88B2C, 0.35f)},
        {ImGuiCol_DragDropTarget, kAccent}, {ImGuiCol_NavCursor, kAccent},
        {ImGuiCol_NavWindowingHighlight, kAccent}, {ImGuiCol_NavWindowingDimBg, rgb(0x000000, 0.4f)},
        {ImGuiCol_ModalWindowDimBg, rgb(0x000000, 0.6f)},
    };
    static_assert(sizeof(palette) / sizeof(palette[0]) == ImGuiCol_COUNT, "Every style color is dark");
    for (const auto& [slot, color] : palette) style.Colors[slot] = color;
}

UiCommand parameter_write(const DeviceSnapshot& snapshot, const CatalogParam& param, uint8_t timbre,
                          const ScalarWireValue& value) {
    UiCommand command{};
    command.kind = UiCommandKind::parameter_write_guarded;
    command.library_generation = snapshot.library_generation;
    command.target = target_of(param, timbre);
    command.address = param.address;
    command.scalar = value;
    // Sound edits are guarded by the sound incarnation and device settings by the config revision.
    if (param.scope == ParamScope::timbre)
        command.guard_a = snapshot.live.timbre[timbre].sound_incarnation;
    else if (param.scope == ParamScope::device || param.scope == ParamScope::device_timbre)
        command.guard_a = snapshot.live.config_revision;
    return command;
}

std::vector<CatalogChoice> offered_choices(const CatalogModel& catalog, const DeviceSnapshot& snapshot,
                                           const CatalogParam& param, uint8_t timbre) {
    for (uint32_t route = 0u; route < SLATE_MODULATION_ROUTE_COUNT; ++route) {
        const bool source = param.parameter_index == slate_modulation_route_source_parameters[route];
        if (!source && param.parameter_index != slate_modulation_route_destination_parameters[route]) continue;
        const RouteRow row = route_row(catalog, snapshot, route, timbre);
        std::vector<CatalogChoice> offered;
        for (const CatalogChoice& choice : param.choices) {
            const int32_t index = choice_index(param.parameter_index, choice.token);
            if (source ? slate::modulation_source_offered(row.engine_mask, index, row.destination, row.algorithm)
                       : slate::modulation_destination_offered(row.engine_mask, row.source, index, row.algorithm))
                offered.push_back(choice);
        }
        return offered;
    }
    return param.choices;
}

struct EditorUi::Impl {
    const CatalogModel& catalog;
    CommandSink sink;
    DawRestoreSource daw;
    const std::vector<Card> cards;
    const DeviceSnapshot* snap{nullptr};
    std::vector<DrawnControl> drawn;

    int requested_tab{-1};
    int requested_library_page{-1};
    bool expand{false};

    int timbre{0};
    int acid_slot{1};
    int program_bank{0};
    int program_slot{1};
    int category_filter{-1};
    int pattern_bank{0};
    int pattern_kind{slate::preset::acid_pattern_record_kind};
    char program_name[kProgramNameBytes + 1u]{"NewProgram"};
    char pattern_name[kPatternNameBytes + 1u]{"NewPattern"};
    char search[64]{};

    Impl(const CatalogModel& c, CommandSink s, DawRestoreSource d)
        : catalog(c), sink(std::move(s)), daw(std::move(d)), cards(build_cards(c)) {}

    const LiveTimbreStatus& status(uint8_t t) const { return snap->live.timbre[t]; }

    // Commands.

    template <class Fill>
    void send(UiCommandKind kind, Fill fill) {
        UiCommand command{};
        command.kind = kind;
        command.library_generation = snap->library_generation;
        fill(command);
        sink(std::move(command));
    }

    void sequence(wire::SequencerAction action, uint8_t t, uint8_t index = 0u, uint32_t phrase = 0u) {
        send(UiCommandKind::sequencer_action, [&](UiCommand& c) {
            c.seq_action = action;
            c.timbre = t;
            c.index = index;
            c.expected_rev = phrase;
        });
    }

    void device(wire::DeviceAction action) {
        send(UiCommandKind::device_action, [&](UiCommand& c) { c.device_action = action; });
    }

    void refresh(uint8_t kind, int bank = 0) {
        send(UiCommandKind::catalog_refresh, [&](UiCommand& c) {
            c.pattern_kind = kind;
            c.bank = static_cast<uint8_t>(bank);
        });
    }

    /* Bank field of a library kind with the banks the device reports holding its file. */
    void bank_selector(int& bank, uint8_t kind) {
        flow(labelled_width("Bank", kNumberFieldWidth));
        ImGui::SetNextItemWidth(kNumberFieldWidth);
        ImGui::InputInt("Bank", &bank);
        bank = std::clamp(bank, 0, static_cast<int>(slate::preset::bank_count) - 1);
        const auto found = snap->catalog_banks.find(kind);
        if (found == snap->catalog_banks.end()) return;
        constexpr size_t kShownBanks = 12u;
        std::string text = format("Listed %u  Populated:", found->second.listed);
        for (size_t i = 0; i < std::min(found->second.populated.size(), kShownBanks); ++i)
            text += format(" %u", found->second.populated[i]);
        if (found->second.populated.size() > kShownBanks) text += " ...";
        flow_note(text);
    }

    void project(wire::ProjectAction action, uint8_t slot) {
        send(UiCommandKind::library_project, [&](UiCommand& c) {
            c.project_action = action;
            c.slot = slot;
        });
    }

    /* The bank whose slots a kind's table shows; its row actions address this bank. */
    uint8_t listed_bank(uint8_t kind) const {
        const auto found = snap->catalog_banks.find(kind);
        return found == snap->catalog_banks.end() ? uint8_t{0} : found->second.listed;
    }

    void program(uint8_t t, wire::ProgramAction action, int bank, int slot, const char* name = "") {
        send(UiCommandKind::library_program, [&](UiCommand& c) {
            c.timbre = t;
            c.program_action = action;
            c.bank = static_cast<uint8_t>(bank);
            c.slot = static_cast<uint8_t>(slot);
            c.text = name;
        });
    }

    // The resident a Pattern library action targets: the selected ACID working slot, else the single resident.
    uint8_t pattern_resident(uint8_t kind) const {
        return kind == slate::preset::acid_pattern_record_kind ? static_cast<uint8_t>(acid_slot) : uint8_t{1};
    }

    bool pattern_status_current(uint8_t kind, uint8_t t) const {
        return snap->pattern_status_loaded[t] && snap->pattern_status[t].kind == kind;
    }

    void read_pattern_status(uint8_t kind, uint8_t t) {
        send(UiCommandKind::pattern_status_read, [&](UiCommand& c) {
            c.pattern_kind = kind;
            c.timbre = t;
        });
    }

    // Sends a Pattern action guarded by the resident's last read (incarnation, revision).
    void pattern(wire::LibraryPatternAction action, uint8_t kind, uint8_t t, uint8_t bank = 0u, uint8_t slot = 0u) {
        const uint8_t resident = pattern_resident(kind);
        const PatternStatusReply& reply = snap->pattern_status[t];
        const PatternWorkingIdentity& working = reply.working[resident - 1u];
        send(UiCommandKind::library_pattern, [&](UiCommand& c) {
            c.pattern_kind = kind;
            c.pattern_action = action;
            c.timbre = t;
            c.index = resident;
            c.guard_a = working.incarnation;
            c.guard_b = working.revision;
            c.bank = bank;
            c.slot = slot;
            c.text = pattern_name;
        });
    }

    // Parameter controls.

    bool visible(const Control& control, uint8_t t, const std::string& needle, const std::string& title) const {
        const CatalogParam& param = *control.param;
        if (param.scope == ParamScope::timbre && !param.active_for_engine(status(t).active_engine)) return false;
        // As on the panel's ROUTES page, only the routes of the selected algorithm are present.
        const auto index = static_cast<uint16_t>(param.parameter_index);
        if (slate::is_fm_route_parameter(index) &&
            !slate::algorithm_uses_fm_route(selected_fm_algorithm(catalog, *snap, t), index))
            return false;
        return needle.empty() || lower(param.name + " " + control.label + " " + title).find(needle) != std::string::npos;
    }

    void write(const CatalogParam& param, uint8_t t, const ScalarWireValue& value) {
        sink(parameter_write(*snap, param, t, value));
    }

    /* Widget spanning `width`, followed by `label`; labels starting with ## are hidden. */
    void control(const CatalogParam& declared, uint8_t t, float width, const char* label, bool enabled = true) {
        const ParamKey key{target_of(declared, t), declared.address};
        const CatalogParam bounded = declared.follows_bank() ? frame_bounded_param(*snap, declared, key.target)
                                                             : CatalogParam{};
        const CatalogParam& param = declared.follows_bank() ? bounded : declared;
        enabled = enabled && bank_enables(*snap, declared, key.target);
        const auto found = snap->values.find(key);
        ScalarWireValue current = found != snap->values.end() ? found->second : catalog.denormalize(param, 0.0);
        // A stored frame beyond the selected bank is shown, and plays, as the last frame.
        if (param.follows_bank() && param.codec == ScalarCodec::int32 && found != snap->values.end() &&
            current.as_int32() > param.max_val)
            current = ScalarWireValue::from_int32(static_cast<int32_t>(param.max_val));
        ImGui::PushID(static_cast<int>(param.address) + static_cast<int>(key.target) * 65536);

        const bool bank = param.bank_kinds != 0u && !snap->asset_banks.empty();
        const bool token_list = !bank && param.codec == ScalarCodec::enum_token && !param.choices.empty();
        const bool check_box = !bank && !token_list && param.is_boolean;
        drawn.push_back({key, check_box ? 0.0f : width, enabled});
        ImGui::BeginDisabled(!enabled);
        if (bank) {
            const int32_t selected = current.as_int32();
            std::string preview = "Bank " + std::to_string(selected);
            for (const auto& entry : snap->asset_banks)
                if (entry.number == selected) preview = std::to_string(selected) + ": " + entry.name;
            ImGui::SetNextItemWidth(width);
            if (ImGui::BeginCombo(label, preview.c_str())) {
                for (const auto& entry : snap->asset_banks) {
                    if (entry.kind == 0u || (param.bank_kinds & (1u << (entry.kind - 1u))) == 0u) continue;
                    const std::string item = std::to_string(entry.number) + ": " + entry.name +
                        (entry.kind == slate::wavetable_format::morph_kind ? " (MORPH)" :
                         " (SINGLE " + std::to_string(entry.frame_count) + ")");
                    if (ImGui::Selectable(item.c_str(), entry.number == selected))
                        write(param, t, ScalarWireValue::from_int32(entry.number));
                }
                ImGui::EndCombo();
            }
        } else if (token_list) {
            const std::string token = current.as_token();
            const std::string preview = token.empty() ? param.choices.front().label : catalog.format_value(param, current);
            ImGui::SetNextItemWidth(width);
            if (ImGui::BeginCombo(label, preview.c_str())) {
                for (const auto& choice : offered_choices(catalog, *snap, param, t)) {
                    ImGui::PushID(choice.token.c_str());
                    if (ImGui::Selectable(choice.label.c_str(), choice.token == token))
                        write(param, t, ScalarWireValue::from_token(choice.token));
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
        } else if (check_box) {
            bool on = current.as_bool();
            if (ImGui::Checkbox(label, &on)) write(param, t, ScalarWireValue::from_bool(on));
        } else {
            numeric(param, t, current, width, label);
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }

    void numeric(const CatalogParam& param, uint8_t t, const ScalarWireValue& current, float width, const char* label) {
        constexpr auto slider_flags = ImGuiSliderFlags_NoInput | ImGuiSliderFlags_NoRoundToFormat;
        const float value_width = std::min(kValueFieldWidth, std::floor(width * 0.5f));
        ImGui::SetNextItemWidth(width - value_width - ImGui::GetStyle().ItemSpacing.x);
        if (param.codec == ScalarCodec::int32) {
            int value = current.as_int32();
            if (ImGui::SliderInt("##slider", &value, static_cast<int>(param.min_val),
                                 static_cast<int>(param.max_val), "", slider_flags))
                write(param, t, ScalarWireValue::from_int32(value));
        } else {
            float value = current.as_float();
            if (ImGui::SliderFloat("##slider", &value, static_cast<float>(param.min_val),
                                   static_cast<float>(param.max_val), "", slider_flags))
                write(param, t, ScalarWireValue::from_float(value));
        }
        ImGui::SameLine();
        const std::string displayed = catalog.format_value(param, current);
        char text[64]{};
        std::snprintf(text, sizeof(text), "%s", displayed.c_str());
        ImGui::SetNextItemWidth(value_width);
        double normalized{};
        if (ImGui::InputText(label, text, sizeof(text),
                             ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll) &&
            displayed != text && catalog.parse_display_value(param, text, normalized))
            write(param, t, catalog.denormalize(param, normalized));
    }

    // Cards.

    bool section(const char* title, ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen) const {
        if (expand) ImGui::SetNextItemOpen(true);
        return ImGui::CollapsingHeader(title, flags);
    }

    std::array<const CatalogParam*, 3> route_fields(uint32_t route) const {
        const auto find = [this](uint16_t index) { return catalog.find_by_name(slate_parameters[index].name); };
        return {find(slate_modulation_route_source_parameters[route]),
                find(slate_modulation_route_destination_parameters[route]),
                find(slate_modulation_route_depth_parameters[route])};
    }

    bool route_visible(uint32_t route, uint8_t t, const std::string& needle) const {
        for (const CatalogParam* field : route_fields(route))
            if (field != nullptr && visible({field, field->label, 0u}, t, needle,
                                            page_title(SLATE_PARAMETER_PAGE_MOD_ROUTES, 0u)))
                return true;
        return false;
    }

    bool card_visible(const Card& card, uint8_t t, const std::string& needle) const {
        if (card.page == SLATE_PARAMETER_PAGE_MOD_ROUTES) {
            for (uint32_t route = 0u; route < SLATE_MODULATION_ROUTE_COUNT; ++route)
                if (route_visible(route, t, needle)) return true;
            return false;
        }
        if (card.page == SLATE_PARAMETER_PAGE_MIDI_FILTERS) return needle.empty();
        const uint8_t owner = card.timbre < 0 ? t : static_cast<uint8_t>(card.timbre);
        // The panel keeps its ROUTES page for an algorithm without routes.
        if (card.page == SLATE_PARAMETER_PAGE_SOUND_FM_ROUTES && needle.empty() &&
            status(owner).active_engine == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM)
            return true;
        return std::any_of(card.controls.begin(), card.controls.end(), [&](const Control& item) {
            return visible(item, owner, needle, card.title);
        });
    }

    /* Cards flow into as many columns as fit the window; each card keeps its own control order. */
    void draw_cards(uint32_t sections, uint8_t t, const std::string& needle) {
        float label_width = 0.0f;
        for (const Card& card : cards) {
            if ((sections & section_bit(card.section)) == 0u) continue;
            const uint8_t owner = card.timbre < 0 ? t : static_cast<uint8_t>(card.timbre);
            for (const Control& item : card.controls)
                if (visible(item, owner, needle, card.title))
                    label_width = std::max(label_width, text_width(item.label.c_str()));
        }
        const ImGuiStyle& style = ImGui::GetStyle();
        const float card_width = kMinControlWidth + style.ItemInnerSpacing.x + label_width +
                                 2.0f * (style.WindowPadding.x + style.CellPadding.x);
        const int columns = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / card_width));

        for (size_t first = 0u, end = 0u; first < cards.size(); first = end) {
            for (end = first + 1u; end < cards.size() && cards[end].group == cards[first].group; ++end) {}
            if ((sections & section_bit(cards[first].section)) == 0u) continue;
            std::vector<const Card*> grid;
            std::vector<const Card*> matrices;
            for (size_t i = first; i < end; ++i)
                if (card_visible(cards[i], t, needle)) (cards[i].controls.empty() ? matrices : grid).push_back(&cards[i]);
            if ((grid.empty() && matrices.empty()) || !section(cards[first].group.c_str())) continue;

            ImGui::PushID(cards[first].group.c_str());
            if (!grid.empty() && ImGui::BeginTable("cards", columns, ImGuiTableFlags_SizingStretchSame)) {
                for (const Card* card : grid) {
                    ImGui::TableNextColumn();
                    draw_card(*card, t, label_width, needle);
                }
                ImGui::EndTable();
            }
            for (const Card* card : matrices) {
                if (card->page == SLATE_PARAMETER_PAGE_MOD_ROUTES) draw_routes(t, needle);
                else draw_midi_filters();
            }
            ImGui::PopID();
        }
    }

    void draw_card(const Card& card, uint8_t t, float label_width, const std::string& needle) {
        const uint8_t owner = card.timbre < 0 ? t : static_cast<uint8_t>(card.timbre);
        ImGui::PushID(&card);
        if (begin_card("card", card.title)) {
            const float width = std::max(kMinControlWidth, ImGui::GetContentRegionAvail().x - label_width -
                                                               ImGui::GetStyle().ItemInnerSpacing.x);
            for (const Control& item : card.controls)
                if (visible(item, owner, needle, card.title)) control(*item.param, owner, width, item.label.c_str());
            if (card.page == SLATE_PARAMETER_PAGE_SOUND_FM_ROUTES) {
                const slate::FmAlgorithm* algorithm = selected_fm_algorithm(catalog, *snap, owner);
                if (algorithm == nullptr || algorithm->route_count == 0u) ImGui::TextDisabled("NO ROUTES");
            }
        }
        ImGui::EndChild();
        ImGui::PopID();
    }

    void draw_routes(uint8_t t, const std::string& needle) {
        std::string invalid;  // Rows the panel would report as INVALID ROUTE.
        // A table in an auto-sized card must ask for stretched columns.
        if (begin_card("routes", page_title(SLATE_PARAMETER_PAGE_MOD_ROUTES, 0u)) &&
            ImGui::BeginTable("routes", 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                                               ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableSetupColumn("Route", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("Source");
            ImGui::TableSetupColumn("Destination");
            ImGui::TableSetupColumn("Depth");
            ImGui::TableHeadersRow();
            for (uint32_t route = 0u; route < SLATE_MODULATION_ROUTE_COUNT; ++route) {
                if (!route_visible(route, t, needle)) continue;
                const bool valid = route_row(catalog, *snap, route, t).valid();
                const ScalarWireValue* depth = stored(catalog, *snap, slate_modulation_route_depth_parameters[route], t);
                const bool dead = !valid && depth != nullptr && depth->as_float() != 0.0f;
                if (dead) invalid += (invalid.empty() ? "" : ", ") + std::to_string(route + 1u);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(dead ? kBad : kText, "%u", route + 1u);
                const auto fields = route_fields(route);
                for (const CatalogParam* field : fields) {
                    ImGui::TableNextColumn();
                    // An unavailable route takes no depth; its source and destination stay open for repair.
                    if (field != nullptr)
                        control(*field, t, ImGui::GetContentRegionAvail().x, "##field", valid || field != fields[2]);
                }
            }
            ImGui::EndTable();
            if (!invalid.empty()) colored_text("INVALID ROUTE: " + invalid, kBad);
        }
        ImGui::EndChild();
    }

    void draw_midi_filters() {
        if (expand) ImGui::SetNextItemOpen(true);
        if (!ImGui::TreeNode(page_title(SLATE_PARAMETER_PAGE_MIDI_FILTERS, 0u).c_str())) return;
        std::array<const slate::preset::MidiDirection*, kMidiDirectionCount> directions{};
        std::array<const CatalogParam*, kMidiDirectionCount> masks{};
        size_t count = 0u;
        for (const auto& port : slate::preset::midi_ports)
            for (const auto* direction : {&port.rx, &port.tx}) {
                directions[count] = direction;
                masks[count++] = catalog.find_by_name(slate_parameters[direction->groups].name);
            }
        if (ImGui::BeginTable("filters", 1 + static_cast<int>(count),
                              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit |
                                  ImGuiTableFlags_NoHostExtendX)) {
            ImGui::TableSetupColumn("Group");
            for (const auto* direction : directions) ImGui::TableSetupColumn(slate_parameters[direction->enable].label);
            ImGui::TableHeadersRow();
            for (const CatalogParam* mask : masks)
                if (mask != nullptr) drawn.push_back({{wire::Target::device, mask->address}, 0.0f});
            for (const auto& entry : slate::preset::midi_group_labels) {
                ImGui::TableNextRow();
                cell(entry.label);
                const auto bit = static_cast<int32_t>(entry.group);
                for (size_t i = 0u; i < count; ++i) {
                    ImGui::TableNextColumn();
                    if (masks[i] == nullptr) continue;
                    const auto found = snap->values.find({wire::Target::device, masks[i]->address});
                    const int32_t value = found != snap->values.end() ? found->second.as_int32()
                                                                       : directions[i]->supported_groups;
                    bool on = (value & bit) != 0;
                    ImGui::PushID(static_cast<int>(i) * 65536 + bit);
                    ImGui::BeginDisabled((directions[i]->supported_groups & bit) == 0);
                    if (ImGui::Checkbox("##group", &on))
                        write(*masks[i], 0u, ScalarWireValue::from_int32(on ? value | bit : value & ~bit));
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
        ImGui::TreePop();
    }

    // Frame.

    void header() {
        const bool connected = snap->state == ConnectionState::connected;
        const bool mismatch = snap->state == ConnectionState::fingerprint_mismatch;
        ImGui::PushStyleColor(ImGuiCol_Text, connected ? kGood : mismatch ? kBad : kWarn);
        ImGui::TextUnformatted(connected ? "[CONNECTED]" : mismatch ? "[CATALOG MISMATCH]" : "[SEARCHING]");
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (!connected) {
            ImGui::TextWrapped("%s", snap->last_error.empty() ? "Waiting for Slate USB cable 1..."
                                                              : snap->last_error.c_str());
            ImGui::Separator();
            return;
        }
        const char* transport_label = "STOPPED";
        switch (snap->live.transport_state) {
        case SLATE_PARAMETER_TRANSPORT_STATUS_WAITING: transport_label = "WAITING"; break;
        case SLATE_PARAMETER_TRANSPORT_STATUS_PLAYING: transport_label = "PLAYING"; break;
        case SLATE_PARAMETER_TRANSPORT_STATUS_LOST: transport_label = "LOST"; break;
        case SLATE_PARAMETER_TRANSPORT_STATUS_STOPPED:
        default: break;
        }
        ImGui::TextWrapped("%s | Proj P%02u | Media: %s | BPM: %u | %s", snap->endpoint_label.c_str(),
                           static_cast<unsigned>(snap->live.active_project),
                           snap->live.media_mounted() ? "Mounted" : "Absent",
                           static_cast<unsigned>(snap->live.stored_bpm),
                           transport_label);

        if (ImGui::Button("Start")) sequence(wire::SequencerAction::transport_start, wire::capture_owner_none);
        if (flow_button("Stop")) sequence(wire::SequencerAction::transport_stop, wire::capture_owner_none);
        if (flow_button("Continue")) sequence(wire::SequencerAction::transport_continue, wire::capture_owner_none);
        if (flow_button("Sync From Slate")) send(UiCommandKind::sync_all, [](UiCommand&) {});
        if (flow_button("Restore DAW State", daw.has_saved_programs && daw.has_saved_programs()))
            send(UiCommandKind::restore_daw_programs, [&](UiCommand& c) { c.slpo_programs = daw.saved_programs(); });
        if (flow_button("PANIC")) device(wire::DeviceAction::panic);
        if (flow_button(snap->live.config_dirty() ? "Save Config*###save_config" : "Save Config###save_config",
                        snap->live.media_mounted())) device(wire::DeviceAction::save_config);
        if (flow_button("Maintenance")) device(wire::DeviceAction::enter_maintenance);

        for (uint8_t t = 0u; t < slate::voice_allocation_timbre_count; ++t) {
            if (!status(t).audition_active()) continue;
            ImGui::AlignTextToFramePadding();
            colored_text(format("AUDITION %c: %s", 'A' + t, status(t).sound_name.c_str()), kWarn);
            if (!status(t).editor_audition()) continue;
            if (flow_button(t == 0u ? "Keep A" : "Keep B"))
                program(t, wire::ProgramAction::audition_keep, program_bank, program_slot);
            if (flow_button(t == 0u ? "Cancel A" : "Cancel B"))
                program(t, wire::ProgramAction::audition_cancel, program_bank, program_slot);
        }
        ImGui::Separator();
    }

    float footer_height() const {
        if (snap->last_status_message.empty()) return 0.0f;
        const float text = ImGui::CalcTextSize(snap->last_status_message.c_str(), nullptr, false,
                                               ImGui::GetContentRegionAvail().x).y;
        return text + ImGui::GetStyle().ItemSpacing.y * 2.0f + 1.0f;  // Separator and message.
    }

    void footer() const {
        if (snap->last_status_message.empty()) return;
        ImGui::Separator();
        colored_text(snap->last_status_message, kTextDim);
    }

    template <class Body>
    void tab(EditorTab id, const char* name, float footer_space, Body body) {
        const ImGuiTabItemFlags flags = requested_tab == static_cast<int>(id) ? ImGuiTabItemFlags_SetSelected : 0;
        if (!ImGui::BeginTabItem(name, nullptr, flags)) return;
        if (ImGui::BeginChild(name, ImVec2(0.0f, -footer_space))) body();
        ImGui::EndChild();
        ImGui::EndTabItem();
    }

    void confirm_modal() {
        constexpr const char* title = "Slate Confirmation";
        if (snap->has_pending_confirm && !ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        if (!snap->has_pending_confirm) {
            ImGui::CloseCurrentPopup();
        } else {
            const ConfirmInfo& info = snap->pending_confirm;
            ImGui::TextUnformatted(CatalogModel::confirm_reason_text(info.reason));
            ImGui::TextDisabled("Target: %u  Bank: %u  Slot/Proj: %u  Token: 0x%08X", static_cast<unsigned>(info.target),
                                static_cast<unsigned>(info.bank), static_cast<unsigned>(info.slot_or_project),
                                info.confirm_token);
            ImGui::Separator();
            const auto decide = [&](const char* label, wire::ConfirmDecision decision) {
                if (!ImGui::Button(label, ImVec2(kDialogButtonWidth, 0.0f))) return;
                send(UiCommandKind::confirm_decision, [&](UiCommand& c) {
                    c.target = info.target;
                    c.confirm_token = info.confirm_token;
                    c.confirm_decision = decision;
                });
                ImGui::CloseCurrentPopup();
            };
            decide("Confirm", wire::ConfirmDecision::confirm);
            ImGui::SameLine();
            decide("Cancel", wire::ConfirmDecision::cancel);
        }
        ImGui::EndPopup();
    }

    // Tabs.

    void timbre_selector() {
        ImGui::RadioButton("Timbre A", &timbre, 0);
        ImGui::SameLine();
        ImGui::RadioButton("Timbre B", &timbre, 1);
    }

    void timbre_tab(uint8_t t) {
        const LiveTimbreStatus& current = status(t);
        ImGui::AlignTextToFramePadding();
        colored_text(format("Sound: B%03u/%03u %s%s", current.program_bank, current.program_slot,
                            current.sound_name.empty() ? "INIT" : current.sound_name.c_str(),
                            current.program_dirty() ? " *" : ""), kText);
        ImGui::SameLine();
        const std::string& b_name = snap->morph_b_names[t];
        if (current.morph_state == wire::morph_state_unloaded) {
            colored_text("  Morph B: Off", kTextDim);
        } else {
            const ImVec4 color = current.morph_active() ? kGood : kWarn;
            const char* suffix = current.morph_mismatch() ? " (ENGINE MISMATCH)" :
                                 current.morph_missing() ? " (MISSING)" : "";
            colored_text(format("  Morph B: B%03u/%03u %s%s", current.morph_bank, current.morph_slot,
                                b_name.empty() ? "" : b_name.c_str(), suffix), color);
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear B"))
                program(t, wire::ProgramAction::morph_clear_b, current.morph_bank, current.morph_slot);
        }
        if (const auto* engine = catalog.find_by_name(slate_parameters[SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE].name)) {
            flow(labelled_width(engine->label.c_str(), kEngineFieldWidth));
            control(*engine, t, kEngineFieldWidth, engine->label.c_str());
        }
        flow(kSearchFieldWidth);
        ImGui::SetNextItemWidth(kSearchFieldWidth);
        ImGui::InputTextWithHint("##filter", "Filter params...", search, sizeof(search));
        flow_note(format("Incarnation %u  Rev %u", current.sound_incarnation, current.sound_revision));
        draw_cards(kTimbreSections, t, lower(search));
    }

    void sequencer_tab() {
        timbre_selector();
        const auto t = static_cast<uint8_t>(timbre);
        const LiveTimbreStatus& current = status(t);
        flow_note(format("Working len: %u  Active: %u  Playhead: %u  Phrase ID: %u", current.working_length,
                         current.active_length, current.active_playhead, current.phrase_identity));
        draw_cards(kSequencerSections, t, {});
        if (section("LINEAR Capture & Phrase")) linear_capture(t);
        if (section("ACID Working Slots & Launch", 0)) acid_slots(t);
    }

    void linear_capture(uint8_t t) {
        const bool armed = snap->live.capture_owner == t &&
                           (snap->live.capture_flags & wire::live_status_capture_armed_mask) != 0;
        ImGui::AlignTextToFramePadding();
        colored_text(format("Capture: %s (len %u)", armed ? "ARMED" : "Idle",
                            armed ? snap->live.capture_length : 0u), kText);
        const uint32_t phrase = status(t).phrase_identity;
        constexpr std::pair<const char*, wire::SequencerAction> actions[] = {
            {"Arm Capture", wire::SequencerAction::capture_arm}, {"Append Rest", wire::SequencerAction::capture_rest},
            {"Append Tie", wire::SequencerAction::capture_tie}, {"Finish", wire::SequencerAction::capture_finish},
            {"Cancel", wire::SequencerAction::capture_cancel}, {"Note Rearm", wire::SequencerAction::note_rearm},
        };
        for (const auto& [label, action] : actions)
            if (flow_button(label)) sequence(action, t, 0u, phrase);
        const uint8_t length = status(t).working_length;
        if (length == 0u) return;
        if (ImGui::Button("Insert Step After 0")) sequence(wire::SequencerAction::insert_after, t, 0u, phrase);
        if (flow_button("Delete Last Step"))
            sequence(wire::SequencerAction::delete_step, t, static_cast<uint8_t>(length - 1u), phrase);
    }

    void acid_slots(uint8_t t) {
        constexpr auto acid = static_cast<uint8_t>(slate::preset::acid_pattern_record_kind);
        if (ImGui::Button("Refresh ACID Status")) read_pattern_status(acid, t);
        flow(labelled_width("Working Slot", kNumberFieldWidth));
        ImGui::SetNextItemWidth(kNumberFieldWidth);
        ImGui::SliderInt("Working Slot", &acid_slot, 1, slate::preset::acid_working_slot_count);
        if (!pattern_status_current(acid, t)) return;
        const PatternStatusReply& reply = snap->pattern_status[t];
        colored_text(format("Playing slot: %u  Queued: %u  Staged: %u", reply.playing.slot, reply.queued.slot,
                            reply.staged.slot), kText);
        if (ImGui::Button("Queue")) pattern(wire::LibraryPatternAction::queue, acid, t);
        if (flow_button("Requeue")) pattern(wire::LibraryPatternAction::requeue, acid, t);
        if (flow_button("Cancel Queue")) pattern(wire::LibraryPatternAction::cancel_queue, acid, t);
        if (flow_button("Clear Slot")) pattern(wire::LibraryPatternAction::clear, acid, t);
    }

    void library_tab() {
        if (!snap->live.media_mounted()) {
            colored_text(format("No USB flash drive mounted on Slate (media_status=%u).", snap->live.media_status), kWarn);
            return;
        }
        if (!ImGui::BeginTabBar("library", ImGuiTabBarFlags_DrawSelectedOverline)) return;
        const auto page = [this](int index, const char* name) {
            const ImGuiTabItemFlags flags = requested_library_page == index ? ImGuiTabItemFlags_SetSelected : 0;
            return ImGui::BeginTabItem(name, nullptr, flags);
        };
        if (page(0, "Projects")) {
            projects();
            ImGui::EndTabItem();
        }
        if (page(1, "Programs")) {
            programs();
            ImGui::EndTabItem();
        }
        if (page(2, "Patterns")) {
            patterns();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
        requested_library_page = -1;
    }

    void projects() {
        if (ImGui::Button("Refresh Projects")) refresh(wire::library_project_kind);
        if (flow_button("INIT Project")) project(wire::ProjectAction::init, snap->live.active_project);
        if (!begin_list("projects", {{"Project", false}, {"Project.slt", false}, {"Actions", true}}))
            return;
        for (const auto& entry : snap->catalog_projects) {
            ImGui::TableNextRow();
            ImGui::PushID(entry.project);
            cell(format("P%03u%s", entry.project, entry.project == snap->live.active_project ? " *" : ""));
            cell(entry.has_project() ? "Yes" : "-");
            ImGui::TableNextColumn();
            if (entry.has_project()) {
                if (ImGui::SmallButton("Load")) project(wire::ProjectAction::load, entry.project);
                ImGui::SameLine();
            }
            if (ImGui::SmallButton("Save")) project(wire::ProjectAction::save, entry.project);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    void programs() {
        timbre_selector();
        const auto t = static_cast<uint8_t>(timbre);
        if (flow_button("Refresh Programs")) refresh(wire::library_program_kind, program_bank);
        bank_selector(program_bank, wire::library_program_kind);
        ImGui::SetNextItemWidth(kNameFieldWidth);
        ImGui::InputText("Program Name", program_name, sizeof(program_name));
        flow(labelled_width("Slot", kNumberFieldWidth));
        ImGui::SetNextItemWidth(kNumberFieldWidth);
        ImGui::InputInt("Slot", &program_slot);
        program_slot = std::clamp(program_slot, 1, static_cast<int>(slate::preset::slot_max));
        if (flow_button("Save Slot")) program(t, wire::ProgramAction::save, program_bank, program_slot, program_name);
        if (flow_button("Rename Slot")) program(t, wire::ProgramAction::rename, program_bank, program_slot, program_name);
        const LiveTimbreStatus& ms = status(t);
        if (ms.morph_state != wire::morph_state_unloaded) {
            if (flow_button("Clear B"))
                program(t, wire::ProgramAction::morph_clear_b, ms.morph_bank, ms.morph_slot);
        }
        if (ImGui::BeginCombo("Category", category_filter < 0 ? "ALL" :
                              slate::preset::program_categories[category_filter])) {
            if (ImGui::Selectable("ALL", category_filter < 0)) category_filter = -1;
            for (int i = 0; i < slate::preset::program_category_count; ++i)
                if (ImGui::Selectable(slate::preset::program_categories[i], category_filter == i)) category_filter = i;
            ImGui::EndCombo();
        }
        if (!begin_list("programs", {{"Slot", false}, {"Engine", false}, {"Name", true}, {"Actions", false}})) return;
        const auto act = [&](wire::ProgramAction action, uint8_t slot) {
            program_bank = listed_bank(wire::library_program_kind);
            program_slot = slot;
            program(t, action, program_bank, slot);
        };
        for (const auto& entry : snap->catalog_programs) {
            if (category_filter >= 0 && (!entry.occupied() || entry.category != category_filter)) continue;
            ImGui::TableNextRow();
            ImGui::PushID(entry.slot);
            cell(format("%3u", entry.slot));
            cell(entry.occupied() ? std::string(CatalogModel::engine_name(entry.engine())) + "\n" +
                                    slate::preset::program_categories[entry.category] : "-");
            cell(entry.occupied() ? entry.name : "(empty)");
            ImGui::TableNextColumn();
            if (entry.occupied()) {
                if (ImGui::SmallButton("Audition")) act(wire::ProgramAction::audition, entry.slot);
                ImGui::SameLine();
                if (ImGui::SmallButton("Load")) act(wire::ProgramAction::load, entry.slot);
                ImGui::SameLine();
                if (ImGui::SmallButton("As B")) act(wire::ProgramAction::morph_load_b, entry.slot);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    void patterns() {
        const char* selected = "";
        for (const auto& kind : catalog.pattern_kinds())
            if (kind.code == pattern_kind) selected = kind.label.c_str();
        ImGui::SetNextItemWidth(kNameFieldWidth);
        if (ImGui::BeginCombo("Pattern Kind", selected)) {
            for (const auto& kind : catalog.pattern_kinds())
                if (ImGui::Selectable(kind.label.c_str(), kind.code == pattern_kind))
                    pattern_kind = kind.code;
            ImGui::EndCombo();
        }
        timbre_selector();
        const auto t = static_cast<uint8_t>(timbre);
        const auto code = static_cast<uint8_t>(pattern_kind);
        if (flow_button("Refresh Patterns")) {
            refresh(code, pattern_bank);
            read_pattern_status(code, t);
        }
        bank_selector(pattern_bank, code);
        ImGui::SetNextItemWidth(kNameFieldWidth);
        ImGui::InputText("Pattern Name", pattern_name, sizeof(pattern_name));
        const bool guarded = pattern_status_current(code, t);
        if (guarded && flow_button("Save")) pattern(wire::LibraryPatternAction::save, code, t);
        if (guarded && flow_button("Return to Working")) pattern(wire::LibraryPatternAction::return_to_working, code, t);
        const auto found = snap->catalog_patterns.find(code);
        if (found == snap->catalog_patterns.end() ||
            !begin_list("patterns", {{"Slot", false}, {"Name", true}, {"Actions", false}}))
            return;
        for (const auto& entry : found->second) {
            ImGui::TableNextRow();
            ImGui::PushID(entry.slot);
            cell(format("%3u", entry.slot));
            cell(entry.occupied() ? entry.name : "(empty)");
            ImGui::TableNextColumn();
            const auto action = [&](const char* label, wire::LibraryPatternAction a) {
                if (ImGui::SmallButton(label)) pattern(a, code, t, listed_bank(code), entry.slot);
                ImGui::SameLine();
            };
            if (guarded) {
                if (entry.occupied()) action("Load", wire::LibraryPatternAction::load);
                action("Save As", wire::LibraryPatternAction::save_as);
            }
            if (entry.occupied()) {
                action("Rename", wire::LibraryPatternAction::rename);
                action("Erase", wire::LibraryPatternAction::erase);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    void system_tab() {
        bool usb_audio = snap->live.usb_audio_enabled();
        if (ImGui::Checkbox("USB Audio Enabled (reconnects USB)", &usb_audio))
            send(UiCommandKind::usb_audio_set, [&](UiCommand& c) { c.flag = usb_audio; });
        draw_cards(kSystemSections, 0u, {});
    }

    void draw() {
        drawn.clear();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("SlateEditorRoot", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
        header();
        const float footer_space = footer_height();
        if (snap->state == ConnectionState::connected && snap->has_live &&
            ImGui::BeginTabBar("main_tabs", ImGuiTabBarFlags_DrawSelectedOverline)) {
            tab(EditorTab::timbre_a, "Timbre A", footer_space, [this] { timbre_tab(0u); });
            tab(EditorTab::timbre_b, "Timbre B", footer_space, [this] { timbre_tab(1u); });
            tab(EditorTab::sequencer, "Sequencer", footer_space, [this] { sequencer_tab(); });
            tab(EditorTab::library, "Library", footer_space, [this] { library_tab(); });
            tab(EditorTab::system, "System & MIDI", footer_space, [this] { system_tab(); });
            ImGui::EndTabBar();
            requested_tab = -1;
        }
        footer();
        confirm_modal();
        ImGui::End();
    }
};

EditorUi::EditorUi(const CatalogModel& catalog, CommandSink sink, DawRestoreSource daw)
    : impl_(std::make_unique<Impl>(catalog, std::move(sink), std::move(daw))) {}

EditorUi::~EditorUi() = default;

void EditorUi::draw(const DeviceSnapshot& snapshot) {
    impl_->snap = &snapshot;
    impl_->draw();
}

void EditorUi::show(EditorTab tab, uint8_t timbre, uint8_t library_page, bool expand) {
    impl_->requested_tab = static_cast<int>(tab);
    impl_->requested_library_page = library_page;
    impl_->timbre = timbre;
    impl_->expand = expand;
}

const std::vector<DrawnControl>& EditorUi::drawn() const { return impl_->drawn; }

} // namespace slate_editor
