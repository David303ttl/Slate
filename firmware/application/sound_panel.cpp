/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "sound_panel.h"
#include "program_randomizer.h"
#include "acid_interpreter.h"
#include "decimal_text.h"
#include "display_text.h"
#include "curve_graph.h"
#include "engine_banks.h"
#include "fm_algorithms.h"
#include "modulation_program.h"
#include "modulation_routes.h"
#include "parameter_controls.h"
#include "preset_morph.h"
#include "shared_pitch.h"
#include "synthesis_runtime.h"
#include <cstring>

namespace {
slate::WavetableBank engine_bank(const slate::ControlSnapshot& snapshot, uint8_t slot) {
    const auto* bank = slate::prepared_bank(slate::engine_bank_fields(snapshot.modulation.engine_id),
                                            snapshot.prepared, slot);
    return bank == nullptr ? slate::WavetableBank{} : *bank;
}
constexpr uint8_t menu_encoder = 0;
constexpr uint8_t first_encoder = 0;
constexpr uint8_t second_encoder = first_encoder + 1u;
constexpr uint8_t third_encoder = second_encoder + 1u;
constexpr uint8_t fourth_encoder = SLATE_PANEL_ENCODERS - 1u;
constexpr uint8_t first_parameter_slot = 1;
constexpr char sub_heading[] = "A SUB ";
constexpr char acid_heading[] = "A ACD ";
constexpr char wavetable_heading[] = "A WT  ";
constexpr char fm_heading[] = "A FM  ";
static_assert(sizeof(fm_heading) == sizeof(sub_heading), "engine headings share the page label column");
constexpr uint8_t wavetable_bank_line_lane_column = 1u;
constexpr uint8_t wavetable_bank_line_prefix_column = 3u;
constexpr uint8_t wavetable_bank_line_name_column = 8u;
constexpr uint8_t wavetable_bank_line_name_bytes = 10u;
constexpr uint8_t wavetable_bank_line_kind_column = SLATE_DISPLAY_COLUMNS - 1u;
constexpr char seq_heading[] = "A SEQ ";
constexpr char perf_heading[] = "PERF ";
constexpr char tools_heading[] = "TOOLS ";
constexpr uint32_t page_label_column = sizeof(sub_heading) - 1;
constexpr uint32_t heading_feedback_column = SLATE_DISPLAY_COLUMNS - sizeof("99/99");
constexpr uint32_t encoder_columns = SLATE_PARAMETER_PANEL_VALUE_COLUMNS;
constexpr uint32_t heading_row = 0;
constexpr uint32_t selection_row = 1;
constexpr uint32_t feedback_row = 2;
constexpr uint32_t help_row = SLATE_DISPLAY_ROWS - 1;
constexpr char unavailable_value[] = "--";
bool has_graph(uint16_t page) {
    return slate_parameter_pages[page].graph_view < SLATE_PARAMETER_GRAPH_COUNT;
}
constexpr uint8_t bank_encoder = 0, slot_encoder = 1, operation_encoder = 2, name_encoder = 3;

bool naming_bank(const slate::PresetOperation* operation) {
    return operation != nullptr && operation->preset_mode() == slate::PresetMode::bank_name;
}

bool filtering_mode(const slate::PresetOperation& operation) {
    return operation.preset_mode() == slate::PresetMode::audition || operation.preset_mode() == slate::PresetMode::load;
}
constexpr uint8_t project_digits = slate::preset::project_folder_digits, slot_digits = 3;
constexpr uint8_t project_label_bytes = 1 + project_digits + 1;
constexpr uint8_t bank_digits = slate::preset::bank_folder_digits;
void write_project_label(uint8_t project, char* label) {
    label[0] = slate::preset::project_folder_prefix;
    slate::write_decimal_digits(label + 1, project_digits, project);
}
void write_slot_number(uint16_t number, char* digits) { slate::write_decimal_digits(digits, slot_digits, number); }
void write_bank_number(uint8_t bank, char* digits) { slate::write_decimal_digits(digits, bank_digits, bank); }
const char* recall_kind_label(slate::preset::Kind kind) {
    switch (kind) {
    case slate::preset::Kind::acid_pattern: return "ACID PATTERN";
    case slate::preset::Kind::linear_pattern: return "LINEAR PATTERN";
    case slate::preset::Kind::euclidean_pattern: return "EUCLID PATTERN";
    default: return "MIDI PROGRAM LOAD";
    }
}
void write_library_address(char (&address)[sizeof("Bank 000  Slot 000")], uint8_t bank, uint16_t slot) {
    write_bank_number(bank, address + sizeof("Bank ") - 1);
    write_slot_number(slot, address + sizeof("Bank 000  Slot ") - 1);
}
constexpr uint8_t filter_route_encoder = 0, filter_group_encoder = 1, filter_value_encoder = 2;
constexpr uint8_t directions_per_port = 2;
constexpr uint8_t midi_direction_count = SLATE_MIDI_PORT_COUNT * directions_per_port;
constexpr uint8_t editor_sections[] = {
    SLATE_PARAMETER_SECTION_SOUND, SLATE_PARAMETER_SECTION_ENV, SLATE_PARAMETER_SECTION_MOD,
    SLATE_PARAMETER_SECTION_PERF, SLATE_PARAMETER_SECTION_SEQ
};
constexpr uint8_t all_groups = 0;
constexpr uint8_t last_group = sizeof(slate::preset::midi_group_labels) / sizeof(slate::preset::midi_group_labels[0]);
constexpr uint8_t revision_hex_digits = 8;
constexpr uint8_t revision_hex_bits = 4;
constexpr uint8_t revision_hex_value_mask = 0x0f;
constexpr uint8_t revision_status_text_bytes = revision_hex_digits + 2;
constexpr uint8_t acid_view_count = 4;
constexpr uint8_t acid_positions_per_view = slate::acid_pitch_position_capacity / acid_view_count;
constexpr int8_t acid_trigger_toggle_period = 2;
constexpr uint32_t slow_detent_interval_us = 120'000, fast_detent_interval_us = 20'000;
constexpr float acceleration_span_us = static_cast<float>(slow_detent_interval_us - fast_detent_interval_us);
constexpr uint16_t fast_sweep_detents = 24;
constexpr uint16_t slot_browse = SLATE_PARAMETER_COUNT;
constexpr char revision_hex[] = "0123456789ABCDEF";
static_assert(acid_positions_per_view * acid_view_count == slate::acid_timing_position_capacity,
              "ACID views must cover the complete timing domain");

const slate::preset::MidiDirection& midi_direction(uint8_t index) {
    const auto& port = slate::preset::midi_ports[index / directions_per_port];
    return index % directions_per_port == 0 ? port.rx : port.tx;
}

uint16_t filter_mask(const slate::preset::MidiDirection& direction, uint8_t group) {
    return group == all_groups ? direction.supported_groups :
           static_cast<uint16_t>(slate::preset::midi_group_labels[group - 1].group);
}

int32_t bounded_selection(int32_t selected, int32_t delta, int32_t min, int32_t max) {
    const auto next = selected + delta;
    return next < min ? min : next > max ? max : next;
}

uint16_t modulation_route_parameter(uint8_t route, uint8_t encoder) {
    if (route >= SLATE_MODULATION_ROUTE_COUNT) return SLATE_PARAMETER_COUNT;
    if (encoder == second_encoder) return slate_modulation_route_source_parameters[route];
    if (encoder == third_encoder) return slate_modulation_route_destination_parameters[route];
    if (encoder == fourth_encoder) return slate_modulation_route_depth_parameters[route];
    return SLATE_PARAMETER_COUNT;
}

bool step_modulation_selector(uint16_t parameter, int32_t detents, uint8_t engine_mask,
                              int32_t source, int32_t destination, bool source_selector,
                              const slate::FmAlgorithm* algorithm,
                              slate_parameter_value& value) {
    const auto& descriptor = slate_parameters[parameter];
    if (detents == 0 || descriptor.choice_count == 0) return false;
    const int32_t direction = detents > 0 ? 1 : -1;
    int32_t remaining = detents > 0 ? detents : -detents;
    const int32_t choice_count = descriptor.choice_count;
    int32_t candidate = value.discrete;
    while (remaining != 0) {
        candidate = (candidate + direction + choice_count) % choice_count;
        const bool offered = source_selector ?
            slate::modulation_source_offered(engine_mask, candidate, destination, algorithm) :
            slate::modulation_destination_offered(engine_mask, source, candidate, algorithm);
        if (offered) --remaining;
    }
    if (candidate == value.discrete) return false;
    value.discrete = candidate;
    return true;
}

slate_parameter_ui indexed_field_binding(uint16_t parameter, uint16_t page, uint8_t engine_mask,
                                         uint8_t encoder) {
    const auto slot = static_cast<uint8_t>(encoder + first_parameter_slot);
    return {parameter, page, -1, slot, engine_mask, false,
            static_cast<uint8_t>(slot * encoder_columns), SLATE_PARAMETER_GESTURE_TURN, 0u};
}

void format_indexed_cursor(char (&text)[sizeof("24/24")], uint8_t index, uint32_t count) {
    constexpr uint32_t digits = sizeof("24") - 1;
    constexpr uint32_t limit = slate::decimal_radix * slate::decimal_radix;
    static_assert(SLATE_MODULATION_ROUTE_COUNT < limit, "route cursor display must fit two digits");
    static_assert(SLATE_MODULATION_SEQUENCE_STEP_COUNT < limit, "sequence cursor display must fit two digits");
    slate::write_decimal_digits(text, digits, static_cast<uint32_t>(index) + 1u);
    text[digits] = '/';
    slate::write_decimal_digits(text + digits + 1, digits, count);
    text[sizeof(text) - 1] = '\0';
}

bool page_applies(const slate_parameter_page& page, uint8_t section, uint8_t engine_mask,
                  slate::SequencePageFilter sequence_pages = {}) {
    if (page.section != section || (page.engine_mask != 0 && (page.engine_mask & engine_mask) == 0)) return false;
    const auto index = static_cast<uint16_t>(&page - slate_parameter_pages);
    if (section == SLATE_PARAMETER_SECTION_TOOLS) return false;
    if (section != SLATE_PARAMETER_SECTION_SEQ) return true;
    if (index == SLATE_PARAMETER_PAGE_SEQ_MODE || index == SLATE_PARAMETER_PAGE_SEQ_TRANSPORT ||
        index == SLATE_PARAMETER_PAGE_SEQ_KEY) return true;
    if (!sequence_pages.active) return false;
    if (index == SLATE_PARAMETER_PAGE_SEQ_EUCLID_LIBRARY || index == SLATE_PARAMETER_PAGE_SEQ_EUCLID_COND)
        return sequence_pages.euclidean;
    if (sequence_pages.acid)
        return (sequence_pages.euclidean &&
                (index == SLATE_PARAMETER_PAGE_SEQ_TIME || index == SLATE_PARAMETER_PAGE_SEQ_RHYTHM)) ||
            index == SLATE_PARAMETER_PAGE_SEQ_ACID_PLAY ||
            index == SLATE_PARAMETER_PAGE_SEQ_ACID_SETUP ||
            index == SLATE_PARAMETER_PAGE_SEQ_ACID_RHYTHM ||
            index == SLATE_PARAMETER_PAGE_SEQ_ACID_LIBRARY ||
            index == SLATE_PARAMETER_PAGE_SEQ_ACID_PITCH ||
            index == SLATE_PARAMETER_PAGE_SEQ_ACID_TIME ||
            index == SLATE_PARAMETER_PAGE_SEQ_ACID_MODIFIERS;
    if (index == SLATE_PARAMETER_PAGE_SEQ_ROOT || index == SLATE_PARAMETER_PAGE_SEQ_TIME) return true;
    if (index == SLATE_PARAMETER_PAGE_SEQ_RHYTHM) return sequence_pages.euclidean;
    return sequence_pages.linear_authoring &&
        (index == SLATE_PARAMETER_PAGE_SEQ_RECORD || index == SLATE_PARAMETER_PAGE_SEQ_EDIT ||
         index == SLATE_PARAMETER_PAGE_SEQ_LINEAR_COND || index == SLATE_PARAMETER_PAGE_SEQ_STRUCTURE ||
         index == SLATE_PARAMETER_PAGE_SEQ_LINEAR_LIBRARY);
}

constexpr char page_member_mark = '#';
constexpr char unsaved_mark = '*';

constexpr uint8_t step_map_cells = 16;
constexpr uint8_t step_map_number_digits = 2;
constexpr char step_map_hit = 'x';
constexpr char step_map_rest = '.';
constexpr char step_map_tie = '-';
constexpr char step_map_condition = '?';
struct StepMap {
    uint8_t first;
    char cells[step_map_cells];
    char buffer[step_map_number_digits + 1 + step_map_cells + 1];

    void begin(uint8_t selected) {
        first = static_cast<uint8_t>(selected / step_map_cells * step_map_cells);
        for (auto& cell : cells) cell = ' ';
    }
    const char* text() {
        slate::write_decimal_digits(buffer, step_map_number_digits, first + 1u);
        buffer[step_map_number_digits] = ' ';
        uint8_t end = step_map_number_digits + 1;
        for (const auto cell : cells) buffer[end++] = cell;
        while (end > step_map_number_digits + 1 && buffer[end - 1] == ' ') --end;
        buffer[end] = '\0';
        return buffer;
    }
};
constexpr uint8_t loop_bar_digits = 2;
constexpr uint8_t loop_bar_digits_offset = 4;
constexpr uint8_t loop_bars_digits_offset = 7;
constexpr char name_cursor_placeholder = '_';

const slate_parameter_value* available_parameter(const slate::ControlSnapshot& snapshot, uint32_t parameter) {
    if (slate::parameter_inactive(snapshot.view(), parameter)) return nullptr;
    if (!slate::bank_enables(slate::engine_bank_fields(snapshot.modulation.engine_id), snapshot.prepared, parameter))
        return nullptr;
    return slate::control_parameter(snapshot.view(), parameter);
}

const slate::FmAlgorithm* selected_fm_algorithm(const slate::PreparedControls& view) {
    const auto* value = slate::control_parameter(view, SLATE_PARAMETER_ENGINE_FM_ALGORITHM);
    return value == nullptr ? nullptr : slate::fm_algorithm_choice(value->discrete);
}

constexpr uint16_t fm_level_parameters[slate::fm_operator_count]{SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL,
    SLATE_PARAMETER_ENGINE_FM_OP2_LEVEL, SLATE_PARAMETER_ENGINE_FM_OP3_LEVEL, SLATE_PARAMETER_ENGINE_FM_OP4_LEVEL};
constexpr char fm_role_carrier = 'C', fm_role_modulator = 'M', fm_role_both = 'B', fm_role_idle = '-';
constexpr uint8_t fm_route_part_fields = SLATE_PANEL_ENCODERS;
static_assert((slate::fm_algorithm_route_capacity + fm_route_part_fields - 1u) / fm_route_part_fields <
              SLATE_PARAMETER_DISPLAY_RADIX, "route part display must fit one digit");

uint8_t fm_destinations(const slate::FmAlgorithm& algorithm, uint8_t op) {
    return static_cast<uint8_t>(algorithm.destinations[op] | algorithm.delayed[op]);
}

bool nonzero(const slate::PreparedControls& view, uint16_t parameter) {
    const auto* value = slate::control_parameter(view, parameter);
    return value != nullptr && value->continuous != 0;
}

char fm_operator_role(const slate::PreparedControls& view, const slate::FmAlgorithm& algorithm, uint8_t op) {
    const bool carrier = nonzero(view, fm_level_parameters[op]);
    bool modulator = false;
    for (uint8_t index = 0; index < algorithm.route_count; ++index) {
        const auto& route = slate::fm_route_fields[algorithm.routes[index]];
        modulator = modulator || (route.source == op && nonzero(view, route.parameter));
    }
    return carrier ? (modulator ? fm_role_both : fm_role_carrier) : modulator ? fm_role_modulator : fm_role_idle;
}

void write_fm_role_tag(char* line, const slate::PreparedControls& view, const slate::FmAlgorithm& algorithm,
                       uint8_t op) {
    uint32_t used = 0;
    line[used++] = fm_operator_role(view, algorithm, op);
    const uint8_t outgoing = fm_destinations(algorithm, op);
    if (outgoing != 0) line[used++] = '>';
    for (uint8_t other = 0; other < slate::fm_operator_count; ++other)
        if (outgoing & (1u << other)) line[used++] = static_cast<char>('1' + other);
    bool incoming = false;
    for (uint8_t other = 0; other < slate::fm_operator_count; ++other) {
        if (!(fm_destinations(algorithm, other) & (1u << op))) continue;
        if (!incoming) {
            line[used++] = ' ';
            line[used++] = '<';
            incoming = true;
        }
        line[used++] = static_cast<char>('1' + other);
    }
}

void write_fm_role_strip(char* line, const slate::PreparedControls& view, const slate::FmAlgorithm& algorithm) {
    uint32_t used = 0;
    for (uint8_t op = 0; op < slate::fm_operator_count; ++op) {
        if (op != 0) line[used++] = ' ';
        line[used++] = static_cast<char>('1' + op);
        line[used++] = fm_operator_role(view, algorithm, op);
    }
}

uint8_t fm_route_part_count(const slate::FmAlgorithm& algorithm) {
    return static_cast<uint8_t>((algorithm.route_count + fm_route_part_fields - 1u) / fm_route_part_fields);
}

uint16_t fm_route_parameter(const slate::FmAlgorithm& algorithm, uint8_t part, uint8_t encoder) {
    const uint8_t parts = fm_route_part_count(algorithm);
    const uint32_t position = static_cast<uint32_t>(parts == 0 ? 0u : part % parts) * fm_route_part_fields + encoder;
    return position < algorithm.route_count ? slate::fm_route_fields[algorithm.routes[position]].parameter :
        SLATE_PARAMETER_COUNT;
}

void render_algorithm_map(char* cells, const slate::PreparedControls& view, uint8_t timbre) {
    constexpr char feedback_prompt[] = "FB:";
    constexpr uint32_t title_column = sizeof("A ") - 1u;
    constexpr uint32_t feedback_column = SLATE_DISPLAY_COLUMNS - sizeof(feedback_prompt);
    static_assert(title_column + slate::fm_algorithm_title_characters < feedback_column,
                  "MAP heading fits title and feedback operator");
    const auto* feedback = slate::control_parameter(view, SLATE_PARAMETER_ENGINE_FM_FEEDBACK_OPERATOR);
    const auto* selected = selected_fm_algorithm(view);
    if (selected == nullptr || feedback == nullptr) return;
    char line[SLATE_DISPLAY_COLUMNS + 1]{};
    std::memset(line, ' ', SLATE_DISPLAY_COLUMNS);
    line[0] = static_cast<char>('A' + timbre);
    std::memcpy(line + feedback_column, feedback_prompt, sizeof(feedback_prompt) - 1u);
    line[SLATE_DISPLAY_COLUMNS - 1u] = static_cast<char>('1' + feedback->discrete);
    slate::write_display_row(cells, heading_row, line);
    slate::write_display_row(cells, heading_row, selected->title, title_column);
    for (uint8_t row = 0; row < slate::fm_algorithm_map_rows; ++row)
        slate::write_display_row(cells, heading_row + 1u + row, selected->map[row]);
}

const slate::ControlSnapshot* edited_controls(const slate::SynthesisRuntime& synthesis, uint8_t timbre) {
    const auto* pending = synthesis.pending_controls(timbre);
    if (pending != nullptr && !pending->binding_successor) return pending;
    const auto* active = synthesis.active_controls(timbre);
    return active != nullptr && active->generation != 0 ? active : nullptr;
}

const slate_parameter_ui* field_binding(uint16_t page, uint8_t engine_mask, uint8_t encoder,
                                        slate_parameter_gesture gesture = SLATE_PARAMETER_GESTURE_TURN,
                                        uint8_t member = 0, const slate_parameter_ui* after = nullptr) {
    return slate_parameter_page_member_binding(page, engine_mask,
        static_cast<uint8_t>(encoder + first_parameter_slot), SLATE_PARAMETER_ANY_PROVIDER, gesture, member, after);
}

const slate_parameter_ui* sound_field_binding(const slate::ControlSnapshot& snapshot, uint16_t page, uint8_t encoder,
                                              slate_parameter_gesture gesture, uint8_t member) {
    const auto engine_mask = snapshot.modulation.layout->engine_mask;
    const auto* first = field_binding(page, engine_mask, encoder, gesture, member);
    const auto& fields = slate::engine_bank_fields(snapshot.modulation.engine_id);
    for (const auto* binding = first; binding != nullptr;
         binding = field_binding(page, engine_mask, encoder, gesture, member, binding))
        if (slate::bank_enables(fields, snapshot.prepared, binding->parameter_index)) return binding;
    return first;
}

bool acid_owned_page(slate::SequencePageFilter pages, uint16_t page) {
    return pages.acid && page != SLATE_PARAMETER_PAGE_SEQ_TRANSPORT && page != SLATE_PARAMETER_PAGE_SEQ_KEY && page != SLATE_PARAMETER_PAGE_SEQ_TIME &&
           page != SLATE_PARAMETER_PAGE_SEQ_RHYTHM && page != SLATE_PARAMETER_PAGE_SEQ_EUCLID_COND &&
           page != SLATE_PARAMETER_PAGE_SEQ_EUCLID_LIBRARY;
}

slate_parameter_gesture field_gesture(slate_parameter_gesture selected, uint16_t page,
                                      uint8_t engine_mask, uint8_t encoder) {
    return selected != SLATE_PARAMETER_GESTURE_TURN && field_binding(page, engine_mask, encoder, selected) != nullptr ?
        selected : SLATE_PARAMETER_GESTURE_TURN;
}

uint8_t frame_limit(const slate::ControlSnapshot& snapshot, uint32_t parameter) {
    return slate::selected_bank_frames(slate::engine_bank_fields(snapshot.modulation.engine_id), snapshot.prepared,
                                       parameter);
}

float native_value(const slate_parameter_descriptor& descriptor, slate_parameter_value value) {
    return descriptor.type == SLATE_PARAMETER_CONTINUOUS ? value.continuous : static_cast<float>(value.discrete);
}

int32_t fast_detent_steps(uint16_t parameter) {
    const auto& descriptor = slate_parameters[parameter];
    if (descriptor.type == SLATE_PARAMETER_ENUM || descriptor.type == SLATE_PARAMETER_BOOL ||
        parameter == SLATE_PARAMETER_LINEAR_STEP_INDEX || parameter == SLATE_PARAMETER_LINEAR_POSITION ||
        parameter == SLATE_PARAMETER_LINEAR_STRUCTURE_LENGTH ||
        parameter == SLATE_PARAMETER_EUCLIDEAN_STEP_INDEX ||
        parameter == SLATE_PARAMETER_ACID_PITCH_INDEX || parameter == SLATE_PARAMETER_ACID_TIME_INDEX) return 1;
    uint16_t last = 0;
    if (!slate_parameter_editor_index(parameter, descriptor.maximum, false, &last)) return 1;
    return std::max<int32_t>(1, (last + 1) / fast_sweep_detents);
}

int32_t accelerated_steps(uint32_t interval_us, int32_t fastest) {
    if (interval_us == 0 || interval_us >= slow_detent_interval_us) return 1;
    const float speed = interval_us <= fast_detent_interval_us ? 1 :
        static_cast<float>(slow_detent_interval_us - interval_us) / acceleration_span_us;
    return 1 + static_cast<int32_t>(static_cast<float>(fastest - 1) * speed * speed +
                                    SLATE_PARAMETER_QUANTIZATION_HALF_STEP);
}

bool step_value(uint16_t parameter, int32_t detents, slate_parameter_value& value) {
    const auto& descriptor = slate_parameters[parameter];
    float stepped = 0;
    if (!slate_parameter_editor_step(parameter, native_value(descriptor, value), detents, false, &stepped))
        return false;
    if (descriptor.type == SLATE_PARAMETER_CONTINUOUS) value.continuous = stepped;
    else value.discrete = static_cast<int32_t>(stepped);
    return true;
}

uint32_t field_length(const char* text, uint32_t width) {
    uint32_t length = 0;
    while (length <= width && text[length] != '\0') ++length;
    return length;
}

bool format_number(char (&text)[SLATE_DISPLAY_COLUMNS + 1], slate_parameter_display_format format,
                   const slate_parameter_descriptor& descriptor) {
    bool leading_zero = true;
    if (descriptor.panel_format == SLATE_PARAMETER_PANEL_FREQUENCY) {
        const auto hz = static_cast<uint32_t>(format.value);
        if (hz >= SLATE_PARAMETER_PANEL_KILOHERTZ_THRESHOLD_HZ) {
            constexpr uint32_t hz_per_tenth = SLATE_PARAMETER_PANEL_KILOHERTZ_TENTH_HZ;
            constexpr uint32_t half_tenth_hz = hz_per_tenth / 2;
            format.value = static_cast<float>((hz + half_tenth_hz) / hz_per_tenth) / SLATE_PARAMETER_DISPLAY_RADIX;
            format.decimals = 1;
            format.unit_suffix = "K";
        } else {
            if (hz >= SLATE_PARAMETER_DISPLAY_RADIX) format.decimals = 0;
            else if (hz >= 1u && format.decimals > 1u) format.decimals = 1u;
            format.unit_suffix = "";
        }
    } else if (descriptor.panel_format == SLATE_PARAMETER_PANEL_OMIT_UNIT) {
        format.unit_suffix = "";
    } else if (descriptor.panel_format == SLATE_PARAMETER_PANEL_TWO_DIGITS) {
        format.unit_suffix = "";
    } else if (descriptor.panel_format == SLATE_PARAMETER_PANEL_FRACTION) {
        const float magnitude = std::fabs(format.value);
        leading_zero = magnitude == 0 || magnitude == 1;
        if (leading_zero) format.decimals = 0;
    } else if (descriptor.display_kind[0] == 't') {
        format.unit_suffix = format.unit_suffix[0] == 'm' ? "m" : "";
    }
    char digits[SLATE_DISPLAY_COLUMNS];
    uint8_t used = 0;
    const float absolute = std::fabs(format.value);
    const bool sign = format.value < 0 || format.show_positive_sign;
    const auto unit_length = field_length(format.unit_suffix, encoder_columns);
    for (;; --format.decimals) {
        const float rounded = absolute * static_cast<float>(slate_parameter_display_scale(format.decimals)) +
            SLATE_PARAMETER_QUANTIZATION_HALF_STEP;
        if (!(rounded < static_cast<float>(UINT32_MAX))) return false;
        uint32_t scaled = static_cast<uint32_t>(rounded);
        used = 0;
        do {
            digits[used++] = static_cast<char>('0' + scaled % SLATE_PARAMETER_DISPLAY_RADIX);
            scaled /= SLATE_PARAMETER_DISPLAY_RADIX;
        } while (scaled != 0 || used < (descriptor.panel_format == SLATE_PARAMETER_PANEL_TWO_DIGITS ?
                  SLATE_PARAMETER_PANEL_MINIMUM_PADDED_DIGITS : format.decimals + leading_zero));
        if (format.decimals == 0 || used + sign + 1u + unit_length <= encoder_columns) break;
    }
    uint8_t position = 0;
    if (sign) text[position++] = format.value < 0 ? '-' : '+';
    while (used != 0) {
        if (used == format.decimals) text[position++] = '.';
        text[position++] = digits[--used];
    }
    for (const char* unit = format.unit_suffix; *unit != '\0'; ++unit) {
        if (position == SLATE_DISPLAY_COLUMNS) return false;
        text[position++] = *unit;
    }
    text[position] = '\0';
    return true;
}

void render_field_text(char* cells, uint32_t end, uint32_t space, const char* label, const char* text) {
    constexpr uint32_t label_columns = SLATE_PARAMETER_PANEL_LABEL_COLUMNS;
    const uint32_t label_capacity = space < label_columns ? space : label_columns;
    const uint32_t label_length = field_length(label, label_capacity);
    if (label_length > label_capacity) return;
    slate::write_display_row(cells, selection_row, label, end - label_length);
    const uint32_t value_capacity = space < encoder_columns ? space : encoder_columns;
    uint32_t value_length = field_length(text, value_capacity);
    if (value_length > value_capacity) {
        text = unavailable_value;
        value_length = sizeof(unavailable_value) - 1;
        if (value_length > value_capacity) return;
    }
    slate::write_display_row(cells, feedback_row, text, end - value_length);
}

void render_encoder_text(char* cells, uint8_t encoder, const char* label, const char* text) {
    render_field_text(cells, static_cast<uint32_t>(encoder + 1u) * encoder_columns, encoder_columns, label, text);
}

using slate::CaptureAction;
using slate::LinearPublication;
using slate::SequencerRuntime;
using slate::TransportCommand;
using slate::TransportState;

struct CaptureChoices {
    CaptureAction first;
    CaptureAction last;
    bool available;
};

CaptureChoices capture_choices(const slate::SynthesisRuntime& synthesis, uint8_t timbre) {
    const auto& linear = synthesis.sequencer();
    const auto owner = linear.capture_owner();
    if (owner == timbre) {
        const auto first = linear.draft_length() == slate::linear_phrase_capacity ?
            CaptureAction::finish : CaptureAction::rest;
        return {first, CaptureAction::cancel, true};
    }
    return {CaptureAction::arm, CaptureAction::arm,
            owner == SequencerRuntime::no_capture_owner && !synthesis.transport().running() && linear.enabled(timbre)};
}

int32_t capture_selection(CaptureAction action, CaptureChoices choices) {
    const auto selection = static_cast<int32_t>(action);
    const auto first = static_cast<int32_t>(choices.first);
    const auto last = static_cast<int32_t>(choices.last);
    return selection < first ? first : selection > last ? last : selection;
}

uint8_t edit_index(const slate::LinearPhrase& phrase, uint8_t index) {
    return index < phrase.length ? index : static_cast<uint8_t>(phrase.length - 1);
}

const char* transport_label(TransportState status) {
    return slate_parameters[SLATE_PARAMETER_TRANSPORT_STATUS].choices[static_cast<uint8_t>(status)].compact_label;
}

const char* engine_label(slate::EngineId engine) {
    const auto choice = slate::engine_choice(engine);
    return choice < 0 ? unavailable_value : slate_parameters[SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE].choices[choice].compact_label;
}

bool note_annotation(const slate::SynthesisRuntime& synthesis, uint8_t timbre, uint32_t parameter,
                     slate_parameter_value value, uint8_t& key) {
    switch (parameter) {
    case SLATE_PARAMETER_LINEAR_RECORD_ROOT:
    case SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT:
    case SLATE_PARAMETER_LINEAR_CAPTURE_ROOT:
        key = static_cast<uint8_t>(value.discrete);
        return true;
    case SLATE_PARAMETER_LINEAR_STEP_OFFSET: {
        slate::ResolvedPitch pitch{};
        if (!synthesis.resolve_linear_pitch(timbre, value.discrete, pitch)) return false;
        key = pitch.key;
        return true;
    }
    default:
        return false;
    }
}

void render_note_name(char* cells, uint32_t end_column, uint8_t key) {
    char name[encoder_columns + 1]{};
    if (slate::SharedPitchService::write_scientific_name(key, name, sizeof(name)))
        slate::write_display_row(cells, help_row, name, end_column - field_length(name, encoder_columns));
}

struct StatusLine {
    uint32_t columns{SLATE_DISPLAY_COLUMNS};
    char text[SLATE_DISPLAY_COLUMNS + 1]{};
    uint32_t used{};

    bool append(const char* value, bool separated = false) {
        const bool space = separated && used != 0;
        if (used + space > columns) return false;
        const auto available = columns - used - space;
        const auto length = field_length(value, available);
        if (length > available) return false;
        if (space) text[used++] = ' ';
        for (uint32_t index = 0; index < length; ++index) text[used++] = value[index];
        return true;
    }
    void number(uint8_t value, bool available, bool padded = false) {
        if (!available) {
            (void)append(unavailable_value);
            return;
        }
        char digits[sizeof("255")] = {};
        char* const end = digits + sizeof(digits) - 1;
        char* start = slate::write_decimal_before(end, value);
        if (padded && static_cast<uint32_t>(end - start) < SLATE_PARAMETER_PANEL_MINIMUM_PADDED_DIGITS)
            *--start = '0';
        (void)append(start);
    }
};

void write_revision(char (&text)[revision_hex_digits + 1], uint32_t revision) {
    for (uint8_t index = 0; index < revision_hex_digits; ++index) {
        const auto shift = static_cast<uint8_t>((revision_hex_digits - index - 1u) * revision_hex_bits);
        text[index] = revision_hex[(revision >> shift) & revision_hex_value_mask];
    }
}

bool acid_editor(const slate::AcidResidentState* resident) {
    return resident != nullptr && resident->editor.valid &&
        resident->editor.slot < slate::acid_working_pattern_slot_count &&
        resident->editor.incarnation == resident->slot_incarnation[resident->editor.slot];
}

bool acid_pitch_draft_matches(const slate::AcidResidentState& resident, uint8_t position) {
    const auto& draft = resident.pitch_draft;
    return draft.active && resident.editor.valid && draft.slot == resident.editor.slot &&
        draft.incarnation == resident.editor.incarnation && draft.position == position;
}

bool acid_time_draft_matches(const slate::AcidResidentState& resident, uint8_t position) {
    const auto& draft = resident.time_draft;
    return draft.active && resident.editor.valid && draft.slot == resident.editor.slot &&
        draft.incarnation == resident.editor.incarnation && draft.position == position;
}

const char* pattern_library_status(slate::FatStatus status) {
    switch (status) {
    case slate::FatStatus::absent: return "NOKEY";
    case slate::FatStatus::waiting: return "WAIT";
    case slate::FatStatus::ready:
    case slate::FatStatus::loaded:
    case slate::FatStatus::located: return "READY";
    case slate::FatStatus::pending: return "READ";
    case slate::FatStatus::missing: return "EMPTY";
    case slate::FatStatus::damaged: return "BAD";
    case slate::FatStatus::version: return "VERS";
    case slate::FatStatus::busy: return "BUSY";
    case slate::FatStatus::confirmation: return "OK?";
    case slate::FatStatus::saved: return "SAVE";
    case slate::FatStatus::deleted: return "DEL";
    case slate::FatStatus::stale: return "STALE";
    case slate::FatStatus::range: return "RANGE";
    case slate::FatStatus::unsupported: return "UNSUP";
    case slate::FatStatus::write_fail: return "WRITE";
    case slate::FatStatus::read_only: return "LOCK";
    case slate::FatStatus::io: return "I/O";
    case slate::FatStatus::timeout: return "TIME";
    case slate::FatStatus::limit: return "LIMIT";
    case slate::FatStatus::full: return "FULL";
    case slate::FatStatus::occupied: return "EXIST";
    case slate::FatStatus::page: return "PAGE";
    case slate::FatStatus::bytes: return "DATA";
    case slate::FatStatus::end: return "END";
    case slate::FatStatus::input: return "WRITE";
    case slate::FatStatus::written: return "DONE";
    case slate::FatStatus::recall_fault: return "FAULT";
    default: return "ERROR";
    }
}

void append_mode_detail(StatusLine& detail, const SequencerRuntime& linear, uint8_t timbre, TransportState status,
                        LinearPublication pending_class) {
    slate_parameter_value trigger{};
    const bool have_trigger = linear.read_setting(timbre, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger);
    if (status == TransportState::lost) {
        (void)detail.append("CLK LOST");
    } else if (linear.euclidean_direct_mode(timbre)) {
        slate_parameter_value mute{};
        (void)linear.read_setting(timbre, SLATE_PARAMETER_EUCLIDEAN_MUTE, mute);
        (void)detail.append(mute.discrete != 0 ? "EUC MUTE" : "EUC DIRECT");
        (void)detail.append(status == TransportState::playing ? "RUN" : transport_label(status), true);
    } else if (!linear.enabled(timbre)) {
        (void)detail.append("OFF");
    } else if (have_trigger && trigger.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE) {
        if (status != TransportState::playing) (void)detail.append("WAIT CLK");
        else {
            uint8_t root{};
            (void)detail.append(linear.note_session_root(timbre, root) ? "NOTE RUN" : "WAIT ROOT");
            if (pending_class == LinearPublication::none) (void)detail.append("PUSH REARM", true);
        }
    } else {
        (void)detail.append(have_trigger && trigger.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN ?
                            "EUC" : "CLK");
        const char* const state = status == TransportState::playing ? "RUN" : transport_label(status);
        (void)detail.append(state, true);
    }
}

StepMap linear_condition_map(const slate::LinearPhrase& phrase, uint8_t edit_position) {
    StepMap map{};
    const auto selected = edit_index(phrase, edit_position);
    map.begin(selected);
    for (uint8_t cell = 0; cell < step_map_cells; ++cell) {
        const auto index = static_cast<uint8_t>(map.first + cell);
        if (index >= phrase.length) break;
        const auto& step = phrase.steps[index];
        map.cells[cell] = step.kind == slate::LinearStepKind::rest ? step_map_rest :
                          step.kind == slate::LinearStepKind::tie ? step_map_tie :
                          step.condition != slate::step_condition_always ? step_map_condition : step_map_hit;
    }
    return map;
}

StepMap euclidean_condition_map(const slate::EuclideanPrepared& prepared, uint8_t selected) {
    const auto& rhythm = prepared.controls;
    StepMap map{};
    map.begin(selected);
    for (uint8_t cell = 0; cell < step_map_cells; ++cell) {
        const auto index = static_cast<uint8_t>(map.first + cell);
        if (index >= rhythm.steps) break;
        map.cells[cell] = (prepared.mask & (UINT64_C(1) << index)) == 0 ? step_map_rest :
                          rhythm.conditions[index] != slate::step_condition_always ? step_map_condition :
                                                                              step_map_hit;
    }
    return map;
}
}

const char* slate::SoundPanel::field_text(const slate_parameter_ui& binding, const slate_parameter_value* value,
                                          NumericDisplayCache& cache, bool* formatted) const {
    const auto& descriptor = slate_parameters[binding.parameter_index];
    const char* text = unavailable_value;
    if (value != nullptr && binding.parameter_index == SLATE_PARAMETER_ENGINE_KICK_TUNE_NOTE) {
        cache.parameter_index = binding.parameter_index;
        return SharedPitchService::write_scientific_name(static_cast<uint8_t>(value->discrete), cache.text,
                                                        sizeof(cache.text)) ? cache.text : unavailable_value;
    }
    if (value != nullptr && descriptor.display_off_label != nullptr &&
        (descriptor.type == SLATE_PARAMETER_CONTINUOUS ? value->continuous == descriptor.minimum :
         descriptor.type == SLATE_PARAMETER_DISCRETE && value->discrete == static_cast<int32_t>(descriptor.minimum)))
        return descriptor.display_off_label;
    if (value != nullptr && descriptor.type == SLATE_PARAMETER_BOOL) {
        text = value->discrete != 0 ? "ON" : "OFF";
    } else if (value != nullptr && descriptor.type == SLATE_PARAMETER_ENUM) {
        if (static_cast<uint32_t>(value->discrete) < descriptor.choice_count)
            text = descriptor.choices[value->discrete].compact_label;
    } else if (value != nullptr) {
        const float native = native_value(descriptor, *value);
        if (cache.parameter_index != binding.parameter_index || cache.native_value != native) {
            if (formatted != nullptr) *formatted = true;
            cache.parameter_index = binding.parameter_index;
            cache.native_value = native;
            slate_parameter_display_format format{};
            const bool valid = slate_parameter_display_format_value(binding.parameter_index, native, &format);
            if (!valid || !format_number(cache.text, format, descriptor)) {
                std::memcpy(cache.text, unavailable_value, sizeof(unavailable_value));
            }
        }
        text = cache.text;
    }
    return text;
}

bool slate::SoundPanel::update_page_position(uint16_t page, uint8_t engine_mask, SequencePageFilter sequence_pages) const {
    auto& position = page_position_;
    if (position.page == page && position.engine_mask == engine_mask && position.sequence_pages == sequence_pages)
        return false;
    const auto& current = slate_parameter_pages[page];
    position = {page, engine_mask, sequence_pages, 0, 0};
    for (const auto& candidate : slate_parameter_pages) {
        if (!page_applies(candidate, current.section, engine_mask, sequence_pages)) continue;
        ++position.count;
        if (candidate.order <= current.order) ++position.ordinal;
    }
    return true;
}

void slate::SoundPanel::render_heading(char* cells, uint16_t page, uint8_t engine_mask, bool rejected,
                                       SequencePageFilter sequence_pages, uint8_t member) const {
    const auto& current = slate_parameter_pages[page];
    (void)update_page_position(page, engine_mask, sequence_pages);
    const uint32_t ordinal = page_position_.ordinal;
    const uint32_t count = page_position_.count;
    const bool perf = current.section == SLATE_PARAMETER_SECTION_PERF;
    const bool tools = current.section == SLATE_PARAMETER_SECTION_TOOLS;
    const auto* sound = engine_mask == SLATE_PARAMETER_ENGINE_ACID ? acid_heading :
        engine_mask == SLATE_PARAMETER_ENGINE_WAVETABLE ? wavetable_heading :
        engine_mask == SLATE_PARAMETER_ENGINE_KICK ? "A KCK " :
        engine_mask == SLATE_PARAMETER_ENGINE_FM ? fm_heading : sub_heading;
    slate::write_display_row(cells, heading_row, perf ? perf_heading : tools ? tools_heading :
        current.section == SLATE_PARAMETER_SECTION_SEQ ? seq_heading : sound);
    if (perf) cells[heading_feedback_column + 1] = static_cast<char>('A' + timbre_);
    else if (!tools) cells[0] = static_cast<char>('A' + timbre_);
    const uint32_t label_column = perf ? sizeof(perf_heading) - 1 : page_label_column;
    slate::write_display_row(cells, heading_row, current.label, label_column);
    for (uint32_t column = label_column; column < SLATE_DISPLAY_COLUMNS; ++column)
        if (cells[heading_row * SLATE_DISPLAY_COLUMNS + column] == page_member_mark)
            cells[heading_row * SLATE_DISPLAY_COLUMNS + column] = static_cast<char>('0' + member);
    if (rejected) cells[heading_feedback_column] = '!';
    char* remaining = slate::write_decimal_before(cells + SLATE_DISPLAY_COLUMNS, count);
    *--remaining = '/';
    slate::write_decimal_before(remaining, ordinal);
}

void slate::SoundPanel::render_field(char* cells, uint32_t previous_end,
                                     const slate_parameter_ui& binding,
                                     const slate_parameter_value* value, bool fixed_columns,
                                     NumericDisplayCache& cache) const {
    const uint32_t end = binding.lcd_end_column;
    render_field_text(cells, end, end - previous_end - (!fixed_columns && previous_end != 0),
                      slate_parameters[binding.parameter_index].compact_label, field_text(binding, value, cache));
}

void slate::SoundPanel::render_graph_view(ApplicationStatus& display, const slate::ControlSnapshot& snapshot,
                                             const PreparedControls& values,
                                             uint16_t page, uint8_t engine_mask) const {
    constexpr uint32_t label_column = sizeof("A ") - 1u;
    constexpr uint32_t gap_columns = 1;
    const auto& current = slate_parameter_pages[page];
    const auto* binding = graph_encoder_ >= SLATE_PANEL_ENCODERS ? nullptr : field_binding(page, engine_mask, graph_encoder_);
    const auto authored = [&values](uint16_t parameter) -> float {
        const auto* value = control_parameter(values, parameter);
        return value != nullptr ? value->continuous : 0;
    };
    const bool sweep = current.graph_view == SLATE_PARAMETER_GRAPH_KICK_SWEEP ||
        (current.graph_view == SLATE_PARAMETER_GRAPH_KICK_PUNCH && binding != nullptr &&
         binding->parameter_index == SLATE_PARAMETER_ENGINE_KICK_SWEEP_CURVE);
    if (current.graph_view < SLATE_ENVELOPE_ROLE_COUNT)
        render_envelope_graph(display.cells, selection_row, snapshot.prepared.envelopes.roles[current.graph_view]);
    else if (sweep)
        render_kick_sweep_graph(display.cells, selection_row, {
            authored(SLATE_PARAMETER_ENGINE_KICK_SWEEP_DEPTH), authored(SLATE_PARAMETER_ENGINE_KICK_SWEEP_KNEE),
            authored(SLATE_PARAMETER_ENGINE_KICK_SWEEP_DROP), authored(SLATE_PARAMETER_ENGINE_KICK_SWEEP_SETTLE),
            authored(SLATE_PARAMETER_ENGINE_KICK_SWEEP_CURVE)});
    else if (current.graph_view == SLATE_PARAMETER_GRAPH_KICK_BODY)
        render_kick_envelope_graph(display.cells, selection_row, {
            authored(SLATE_PARAMETER_ENGINE_KICK_BODY_ATTACK), authored(SLATE_PARAMETER_ENGINE_KICK_BODY_HOLD),
            authored(SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY), authored(SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY_CURVE)});
    else
        render_kick_envelope_graph(display.cells, selection_row, {
            authored(SLATE_PARAMETER_ENGINE_KICK_PUNCH_ATTACK), 0,
            authored(SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY), authored(SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY_CURVE)});
    display.cells[heading_row * SLATE_DISPLAY_COLUMNS] = static_cast<char>('A' + timbre_);
    slate::write_display_row(display.cells, heading_row, current.label, label_column);
    if (binding == nullptr) return;
    const auto* value = control_parameter(values, binding->parameter_index);
    const char* const label = slate_parameters[binding->parameter_index].compact_label;
    const char* const text = field_text(*binding, value, numeric_display_cache_[graph_encoder_]);
    const uint32_t field_column = label_column + field_length(current.label, SLATE_DISPLAY_COLUMNS) + gap_columns;
    const uint32_t label_length = field_length(label, SLATE_DISPLAY_COLUMNS);
    const uint32_t value_length = field_length(text, encoder_columns + 1u);
    if (value_length > encoder_columns ||
        field_column + label_length + gap_columns + value_length > SLATE_DISPLAY_COLUMNS) return;
    slate::write_display_row(display.cells, heading_row, label, field_column);
    slate::write_display_row(display.cells, heading_row, text, SLATE_DISPLAY_COLUMNS - value_length);
}

slate::SequencePageFilter slate::SoundPanel::sequence_page_filter(const SequencerRuntime& sequencer) const {
    slate_parameter_value mode{};
    if (!sequencer.read_setting(timbre_, SLATE_PARAMETER_LINEAR_MODE, mode)) return {};
    const bool euclidean = sequencer.euclidean_source(timbre_);
    if (mode.discrete == SLATE_PARAMETER_LINEAR_MODE_ACID) return {true, euclidean, false, true};
    if (mode.discrete == SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT) return {true, true, false};
    if (mode.discrete != SLATE_PARAMETER_LINEAR_MODE_LINEAR) return {};
    return {true, euclidean, true};
}

void slate::SoundPanel::select_page(slate_parameter_section section, uint8_t engine_mask,
                                    SequencePageFilter sequence_pages) {
    const auto current_page = editor_page(engine_mask, sequence_pages);
    const bool advance = view_ == View::editor && active_editor_section_ == section;
    uint16_t selected = remembered_editor_page(section, engine_mask, sequence_pages);
    uint16_t next = SLATE_PARAMETER_PAGE_COUNT;
    uint16_t first = SLATE_PARAMETER_PAGE_COUNT;
    if (advance) {
        const auto current_order = slate_parameter_pages[selected].order;
        for (uint16_t index = 0; index < SLATE_PARAMETER_PAGE_COUNT; ++index) {
            const auto& candidate = slate_parameter_pages[index];
            if (!page_applies(candidate, section, engine_mask, sequence_pages)) continue;
            if (first == SLATE_PARAMETER_PAGE_COUNT || candidate.order < slate_parameter_pages[first].order) first = index;
            if (candidate.order > current_order &&
                (next == SLATE_PARAMETER_PAGE_COUNT || candidate.order < slate_parameter_pages[next].order)) next = index;
        }
        selected = next == SLATE_PARAMETER_PAGE_COUNT ? first : next;
    }
    open_editor_page(selected, current_page);
}

void slate::SoundPanel::open_editor_page(uint16_t selected, uint16_t current_page) {
    if (selected != current_page) {
        if (editor_history_size_ == editor_history_capacity) {
            for (uint8_t index = 1; index < editor_history_capacity; ++index)
                editor_history_[index - 1] = editor_history_[index];
            --editor_history_size_;
        }
        editor_history_[editor_history_size_++] = current_page;
    }
    active_editor_section_ = slate_parameter_pages[selected].section;
    view_page_ = no_view_page;
    const auto slot = editor_section_slot(active_editor_section_);
    if (slot < editor_section_count) editor_pages_[timbre_][slot] = selected;
    view_ = View::editor;
    rejected_ = false;
}

bool slate::SoundPanel::back_editor_page(uint8_t engine_mask, SequencePageFilter sequence_pages) {
    const auto visible = editor_page(engine_mask, sequence_pages);
    const auto selected_section = active_editor_section_;
    view_page_ = no_view_page;
    while (editor_history_size_ != 0) {
        const auto previous = editor_history_[--editor_history_size_];
        const auto section = slate_parameter_pages[previous].section;
        const auto slot = editor_section_slot(section);
        if (slot >= editor_section_count) continue;
        active_editor_section_ = section;
        editor_pages_[timbre_][slot] = previous;
        if (editor_page(engine_mask, sequence_pages) != visible) return true;
    }
    active_editor_section_ = selected_section;
    const auto slot = editor_section_slot(selected_section);
    if (slot < editor_section_count) editor_pages_[timbre_][slot] = visible;
    return false;
}

uint8_t slate::SoundPanel::page_member(uint16_t page) const {
    const auto family = slate_parameter_pages[page].family;
    return family < SLATE_PARAMETER_FAMILY_COUNT ? static_cast<uint8_t>(family_cursor_[timbre_][family] + 1u) : 0u;
}

uint16_t slate::SoundPanel::editor_page(uint8_t engine_mask, SequencePageFilter sequence_pages) const {
    return remembered_editor_page(active_editor_section_, engine_mask, sequence_pages);
}

uint16_t slate::SoundPanel::remembered_editor_page(uint8_t section, uint8_t engine_mask,
                                                   SequencePageFilter sequence_pages) const {
    const auto slot = editor_section_slot(section);
    if (slot >= editor_section_count) return SLATE_PARAMETER_PAGE_SOUND_SUB_MIX;
    const auto selected = editor_pages_[timbre_][slot];
    if (selected < SLATE_PARAMETER_PAGE_COUNT &&
        page_applies(slate_parameter_pages[selected], section, engine_mask, sequence_pages)) return selected;

    uint16_t first = SLATE_PARAMETER_PAGE_COUNT;
    for (uint16_t index = 0; index < SLATE_PARAMETER_PAGE_COUNT; ++index) {
        const auto& candidate = slate_parameter_pages[index];
        if (page_applies(candidate, section, engine_mask, sequence_pages) &&
            (first == SLATE_PARAMETER_PAGE_COUNT || candidate.order < slate_parameter_pages[first].order))
            first = index;
    }
    if (first != SLATE_PARAMETER_PAGE_COUNT) editor_pages_[timbre_][slot] = first;
    return first == SLATE_PARAMETER_PAGE_COUNT ? selected : first;
}

void slate::SoundPanel::synchronize_editor_layout(uint8_t engine_mask,
                                                 SequencePageFilter sequence_pages) const {
    if (engine_mask == 0) return;
    const bool initialized = editor_layout_initialized_[timbre_];
    const auto& previous = editor_sequence_layout_[timbre_];
    const bool changed = !initialized || editor_engine_layout_[timbre_] != engine_mask || !(previous == sequence_pages);
    if (!changed) return;

    if (engine_mask == SLATE_PARAMETER_ENGINE_KICK &&
        (!initialized || editor_engine_layout_[timbre_] != engine_mask))
        editor_pages_[timbre_][editor_section_slot(SLATE_PARAMETER_SECTION_PERF)] = SLATE_PARAMETER_PAGE_PERF_KICK_MIX;
    editor_engine_layout_[timbre_] = engine_mask;
    editor_sequence_layout_[timbre_] = sequence_pages;
    editor_layout_initialized_[timbre_] = true;
    for (const auto section : editor_sections)
        (void)remembered_editor_page(section, engine_mask, sequence_pages);
}

uint8_t slate::SoundPanel::editor_section_slot(uint8_t section) {
    switch (section) {
    case SLATE_PARAMETER_SECTION_SOUND: return static_cast<uint8_t>(EditorSectionSlot::sound);
    case SLATE_PARAMETER_SECTION_ENV: return static_cast<uint8_t>(EditorSectionSlot::env);
    case SLATE_PARAMETER_SECTION_MOD: return static_cast<uint8_t>(EditorSectionSlot::mod);
    case SLATE_PARAMETER_SECTION_PERF: return static_cast<uint8_t>(EditorSectionSlot::perf);
    case SLATE_PARAMETER_SECTION_SEQ: return static_cast<uint8_t>(EditorSectionSlot::seq);
    default: return invalid_editor_section_slot;
    }
}

bool slate::SoundPanel::show_performance() const {
    return view_ == View::editor && active_editor_section_ == SLATE_PARAMETER_SECTION_SEQ;
}

uint16_t slate::SoundPanel::performance_page(SequencePageFilter sequence_pages) const {
    return editor_page(0, sequence_pages);
}

slate::PanelAction slate::SoundPanel::turn_program_name(const slate_panel_event& event, PresetOperation* operation) {
    if (operation == nullptr) return PanelAction::none;
    constexpr uint8_t cursor_encoder = 0, character_encoder = 1, insert_delete_encoder = 2;
    constexpr int capacity = preset::program_name_bytes;
    auto* text = operation->mutable_save_name().text;
    const int length = static_cast<int>(field_length(text, capacity - 1));
    const int last = length < capacity ? length : capacity - 1;
    if (event.control == name_encoder && !naming_bank(operation)) {
        auto& category = operation->mutable_save_name().category;
        operation->mark_status_dirty();
        category = static_cast<uint8_t>(bounded_selection(category, event.value, 0,
                                                          preset::program_category_count - 1));
    } else if (event.control == cursor_encoder) {
        const int next = name_cursor_ + event.value;
        name_cursor_ = static_cast<uint8_t>(next < 0 ? 0 : next > last ? last : next);
    } else if (event.control == character_encoder) {
        text[name_cursor_] = preset::step_name_char(name_cursor_, text[name_cursor_], event.value, 'A' - 1);
    } else if (event.control == insert_delete_encoder && event.value < 0 && name_cursor_ < length) {
        const int remaining = length - name_cursor_;
        const int remove = -event.value < remaining ? -event.value : remaining;
        for (int i = name_cursor_; i < length - remove; ++i) text[i] = text[i + remove];
        std::memset(text + length - remove, 0, remove);
    } else if (event.control == insert_delete_encoder && event.value > 0 && length < capacity) {
        const int room = capacity - length;
        const int insert = event.value < room ? event.value : room;
        for (int end = length; end > name_cursor_; --end) text[end + insert - 1] = text[end - 1];
        std::memset(text + name_cursor_, ' ', insert);
    } else return PanelAction::none;
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::turn_preset(const slate_panel_event& event, PanelConfig config) {
    if (preset_submitted_) return PanelAction::none;
    if (preset_kind_ == preset::Kind::config) {
        const bool startup = event.control == slot_encoder;
        const auto* binding = startup ? nullptr : field_binding(SLATE_PARAMETER_PAGE_SETUP_GENERAL, 0, event.control);
        if ((!startup && binding == nullptr) || !config.settings.available()) return PanelAction::none;
        const uint16_t parameter = startup ? SLATE_PARAMETER_PRESET_STARTUP_PROJECT : binding->parameter_index;
        slate_parameter_value value{};
        if (!config.settings.read(timbre_, parameter, value)) return PanelAction::none;
        const auto previous = native_value(slate_parameters[parameter], value);
        if (step_value(parameter, accelerated_detents(event, parameter), value) &&
            native_value(slate_parameters[parameter], value) != previous &&
            config.settings.write(timbre_, parameter, value, event.capture_us)) refresh_preset();
        return PanelAction::redraw;
    }
    const bool program = preset_kind_ == preset::Kind::program;
    const bool save_mode = config.operation != nullptr && config.operation->preset_save_mode();
    if (program && naming_bank(config.operation) &&
        event.control != bank_encoder && event.control != operation_encoder) return PanelAction::none;
    bank_turned_ = program && event.control == bank_encoder;
    if (event.control == name_encoder && program && save_mode && !morph_b_browser_ &&
        (slot_status_ == FatStatus::located || slot_status_ == FatStatus::occupied ||
         slot_status_ == FatStatus::missing)) {
        preset_request_ = PresetRequest::edit_name;
        return PanelAction::redraw;
    }
    scan_direction_ = 1;
    if (program && !save_mode && event.control == name_encoder) {
        filter_.choice = static_cast<uint8_t>(bounded_selection(filter_.choice, event.value, 0,
                                                                preset::program_category_count));
    } else if (morph_b_browser_ && event.control == operation_encoder) {
        filter_.engine = event.value > 0 ? EngineId::unbound : morph_browser_engine_;
    } else if (program && !save_mode && filter_.active() && event.control == slot_encoder) {
        scan_direction_ = event.value < 0 ? -1 : 1;
        advance_filtered_slot();
    } else if (event.control == operation_encoder) {
        if (morph_b_browser_ || config.operation == nullptr) return PanelAction::none;
        const int first = static_cast<int>(program ? PresetMode::audition : PresetMode::load);
        const int last = static_cast<int>(program ? PresetMode::bank_name : PresetMode::save);
        const auto current = config.operation->preset_mode();
        const auto next = static_cast<PresetMode>(bounded_selection(static_cast<int>(current),
            event.value > 0 ? 1 : -1, first, last));
        if (next == current) return PanelAction::none;
        config.operation->set_preset_mode(next);
        if (auditioning(config.operation)) config.operation->next_audition_session();
    } else {
        const bool bank = program && event.control == bank_encoder;
        if (!bank && event.control != slot_encoder) return PanelAction::none;
        const auto last = bank ? preset::bank_count - 1 : program ? preset::slot_max : preset::project_count;
        auto& field = bank ? selection_.bank : selection_.slot;
        const auto next = static_cast<uint8_t>(bounded_selection(field,
            bank ? event.value : accelerated_detents(event, slot_browse), bank ? 0 : 1, last));
        if (field == next) return PanelAction::none;
        field = next;
        if (morph_b_browser_) b_browser_selection_[timbre_] = selection_;
    }
    if (program && event.control != bank_encoder) preview_selection(config.operation);
    else refresh_preset(config.operation);
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::turn_midi(const slate_panel_event& event, PanelConfig config) {
    if (!config.settings.available()) return PanelAction::none;
    uint16_t parameter;
    slate_parameter_value value{};
    if (midi_page_ == SLATE_PARAMETER_PAGE_MIDI_FILTERS) {
        if (event.control == filter_route_encoder) {
            const auto next = bounded_selection(midi_direction_, event.value, 0, midi_direction_count - 1);
            if (next != midi_direction_) midi_group_ = all_groups;
            midi_direction_ = static_cast<uint8_t>(next);
            return PanelAction::redraw;
        }
        const auto& direction = midi_direction(midi_direction_);
        if (event.control == filter_group_encoder) {
            const int delta = event.value > 0 ? 1 : -1;
            for (int next = midi_group_ + delta; next >= all_groups && next <= last_group; next += delta) {
                if ((filter_mask(direction, next) & direction.supported_groups) == 0) continue;
                midi_group_ = static_cast<uint8_t>(next);
                break;
            }
            return PanelAction::redraw;
        }
        if (event.control != filter_value_encoder)
            return PanelAction::none;
        parameter = direction.groups;
        if (!config.settings.read(timbre_, parameter, value)) return PanelAction::none;
        const auto mask = filter_mask(direction, midi_group_);
        value.discrete = event.value > 0 ? value.discrete | mask : value.discrete & ~mask;
    } else {
        const auto* binding = field_binding(midi_page_, 0, event.control);
        if (binding == nullptr || binding->read_only) return PanelAction::none;
        parameter = binding->parameter_index;
        if (!config.settings.read(timbre_, parameter, value) || !step_value(parameter, event.value, value))
            return PanelAction::none;
    }
    rejected_ = !config.settings.write(timbre_, parameter, value, event.capture_us);
    return PanelAction::redraw;
}

int32_t slate::SoundPanel::accelerated_detents(const slate_panel_event& event, uint16_t parameter,
                                               uint32_t generation) {
    if (!(event.flags & SLATE_PANEL_PHYSICAL_DETENT) || (event.value != 1 && event.value != -1)) return event.value;
    const int32_t fastest = parameter == slot_browse ? preset::slot_max / fast_sweep_detents : fast_detent_steps(parameter);
    if (fastest == 1) return event.value;
    const auto& previous = previous_turn_;
    const bool consecutive = previous.control == event.control && previous.parameter == parameter &&
        previous.binding_generation == generation && previous.direction == event.value;
    last_turn_ = {event.capture_us, generation, parameter, event.control, event.value};
    return consecutive ? event.value * accelerated_steps(event.capture_us - previous.capture_us, fastest) : event.value;
}

slate::PanelAction slate::SoundPanel::turn(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                           PanelEditObserver edit, PanelConfig config) {
    previous_turn_ = last_turn_;
    last_turn_ = {};
    if (view_ == View::program_name) return turn_program_name(event, config.operation);
    if (view_ == View::status) return PanelAction::none;
    if (view_ == View::tools && event.control == menu_encoder) {
        const int count = static_cast<int>(Tool::count);
        tool_ = static_cast<Tool>((static_cast<int>(tool_) + event.value % count + count) % count);
        silenced_ = false;
        return PanelAction::redraw;
    }
    if (view_ == View::setup) {
        if (event.control != menu_encoder || setup_exit_prompt_) return PanelAction::none;
        const int count = static_cast<int>(SetupSection::count);
        setup_section_ = static_cast<SetupSection>(
            bounded_selection(static_cast<int>(setup_section_), event.value, 0, count - 1));
        return PanelAction::redraw;
    }
    if (view_ == View::usb_audio && event.control == menu_encoder &&
        !config.usb_audio.reconnecting && !config.usb_audio.failed) {
        usb_audio_choice_ = event.value > 0;
        return PanelAction::redraw;
    }
    if (view_ == View::preset) return turn_preset(event, config);
    if (view_ == View::midi) return turn_midi(event, config);
    if (view_ == View::loop) return turn_loop(event, synthesis, edit);
    if (show_performance()) return turn_performance(event, synthesis, edit, config);
    if (view_ != View::editor) return PanelAction::none;
    const auto* snapshot = edited_controls(synthesis, timbre_);
    if (snapshot == nullptr) return PanelAction::none;
    const auto page = editor_page(snapshot->modulation.layout->engine_mask);
    if (page == SLATE_PARAMETER_PAGE_PERF_MORPH) return turn_morph(event, synthesis, edit, config);
    if (editor_page_kind(page) == EditorPageKind::random) return turn_random(event, synthesis, config, page);
    if (page == SLATE_PARAMETER_PAGE_MOD_ROUTES || page == SLATE_PARAMETER_PAGE_MOD_STEPS)
        return turn_modulation(event, synthesis, edit, config, *snapshot, page);
    slate_parameter_ui route_binding{};
    const auto* binding = editor_binding(*snapshot, config, page, selected_gesture(*snapshot, config, page),
                                         event.control, route_binding);
    if (binding == nullptr || binding->read_only) return PanelAction::none;
    if (view_page_ == page) graph_encoder_ = event.control;
    const auto parameter = binding->parameter_index;
    if (parameter == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE) return turn_engine_choice(event, synthesis, edit, parameter);
    if (parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE) {
        slate_parameter_value value{};
        if (!synthesis.read_performance_setting(timbre_, parameter, value)) return PanelAction::none;
        const auto previous = value.discrete;
        rejected_ = !step_value(parameter, event.value, value);
        if (!rejected_ && value.discrete != previous) {
            edit();
            rejected_ = !synthesis.set_linear_setting(timbre_, parameter, value);
        }
        return PanelAction::redraw;
    }
    slate_parameter_value authored_storage{};
    const auto* current = authored_value(*snapshot, config, parameter, authored_storage);
    if (current == nullptr) return PanelAction::none;
    const auto& bank_fields = slate::engine_bank_fields(snapshot->modulation.engine_id);
    const auto bank_slot = slate::bank_slot(bank_fields, parameter);
    if (bank_slot != slate::no_engine_bank && bank_fields.required)
        return turn_required_bank(event, synthesis, config, *snapshot, parameter, bank_slot);
    const auto& descriptor = slate_parameters[parameter];
    const int32_t detents = bank_slot != slate::no_engine_bank ? event.value :
        accelerated_detents(event, parameter, synthesis.sound_incarnation(timbre_));
    slate_parameter_value value = *current;
    const auto& loading = config.banks;
    if (loading.loading && loading.from_panel && loading.timbre == timbre_ && loading.parameter == parameter)
        value = loading.value;
    const auto frames = frame_limit(*snapshot, parameter);
    if (frames != 0) {
        const auto playable = effective_wavetable_frame(static_cast<uint8_t>(value.discrete), frames);
        value.discrete = bounded_selection(playable, detents, 1, frames);
        rejected_ = false;
        if (value.discrete == playable) return PanelAction::redraw;
    } else if (bank_slot != slate::no_engine_bank && config.banks.directory != nullptr) {
        value.discrete = config.banks.directory->neighbor(static_cast<uint8_t>(value.discrete), detents);
        rejected_ = false;
    } else rejected_ = !step_value(parameter, detents, value);
    if (!rejected_) {
        if (native_value(descriptor, value) != native_value(descriptor, *current)) edit();
        submit_edit(synthesis, config, parameter, value,
                    bank_slot == slate::no_engine_bank ? int8_t{0} : detents < 0 ? int8_t{-1} : int8_t{1});
    }
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::turn_morph(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                                 PanelEditObserver edit, PanelConfig config) {
    if (event.control == first_encoder) {
        slate_parameter_value value{};
        value.continuous = config.morph != nullptr ? config.morph->target(timbre_) : morph_amount_min;
        const int32_t detents = accelerated_detents(event, SLATE_PARAMETER_MORPH_AMOUNT,
                                                    synthesis.sound_incarnation(timbre_));
        rejected_ = config.morph == nullptr || !step_value(SLATE_PARAMETER_MORPH_AMOUNT, detents, value);
        if (!rejected_ && config.morph->set_target(timbre_, value.continuous)) edit();
        return PanelAction::redraw;
    }
    if (event.control == second_encoder) {
        rejected_ = config.operation == nullptr || config.morph == nullptr;
        if (rejected_) return PanelAction::redraw;
        preset_kind_ = preset::Kind::program;
        morph_b_browser_ = true;
        morph_browser_engine_ = synthesis.bound_engine(timbre_);
        filter_ = {0, morph_browser_engine_};
        config.operation->set_preset_mode(PresetMode::load);
        selection_ = config.morph->b_address(timbre_).linked() ?
            config.morph->b_address(timbre_) : b_browser_selection_[timbre_];
        view_ = View::preset;
        refresh_preset(config.operation);
        return PanelAction::redraw;
    }
    if (event.control == third_encoder) {
        rejected_ = config.morph == nullptr ||
            (!config.morph->b_address(timbre_).linked() && !config.morph->b_loaded(timbre_) &&
             !config.morph->b_missing(timbre_));
        morph_clear_armed_ = !rejected_;
        return PanelAction::redraw;
    }
    return PanelAction::redraw;
}

namespace {
struct RandomGroupField {
    uint8_t group;
    const char* label;
};
constexpr RandomGroupField random_group_fields[SLATE_PANEL_ENCODERS] = {
    {SLATE_RANDOMIZE_GROUP_OSC, "OSC"}, {SLATE_RANDOMIZE_GROUP_FILTER, "FILT"},
    {SLATE_RANDOMIZE_GROUP_ENV, "ENV"}, {SLATE_RANDOMIZE_GROUP_MOD, "MOD"}};
constexpr const char* random_mode_labels[] = {"MUT", "FULL", "UNDO"};

uint8_t toggled_group(uint8_t groups, uint8_t group, int32_t delta) {
    return static_cast<uint8_t>(delta > 0 ? groups | group : groups & ~group);
}
}

slate::PanelAction slate::SoundPanel::turn_random(const slate_panel_event& event, const SynthesisRuntime& synthesis,
                                                  PanelConfig config, uint16_t page) {
    rejected_ = config.randomizer == nullptr || config.morph == nullptr || config.randomizer->active(timbre_);
    if (rejected_) return PanelAction::redraw;
    auto& settings = config.randomizer->settings(timbre_);
    if (page == SLATE_PARAMETER_PAGE_PERF_RANDOM_GROUPS) {
        settings.groups = toggled_group(settings.groups, random_group_fields[event.control].group, event.value);
        return PanelAction::redraw;
    }
    switch (event.control) {
    case first_encoder: {
        const bool undo = config.randomizer->can_undo(timbre_, synthesis, *config.morph);
        const auto last = static_cast<int32_t>(undo ? RandomMode::undo : RandomMode::full);
        settings.mode = static_cast<RandomMode>(bounded_selection(
            std::min(static_cast<int32_t>(settings.mode), last), event.value, 0, last));
        break;
    }
    case second_encoder:
        settings.amount_percent = static_cast<uint8_t>(bounded_selection(
            settings.amount_percent, event.value, 0, randomize_amount_max_percent));
        break;
    case fourth_encoder:
        settings.groups = toggled_group(settings.groups, SLATE_RANDOMIZE_GROUP_PERF, event.value);
        break;
    default: break;
    }
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::press_random(const SynthesisRuntime& synthesis, PanelEditObserver edit,
                                                   PanelConfig config) {
    rejected_ = config.randomizer == nullptr || config.morph == nullptr || editor_busy(synthesis, config) ||
        config.write_busy || config.preset_job_active ||
        (config.operation != nullptr && config.operation->audition_active()) ||
        config.randomizer->begin(timbre_, synthesis, *config.morph) != RandomStatus::started;
    if (!rejected_) edit();
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::turn_modulation(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                                      PanelEditObserver edit, PanelConfig config,
                                                      const ControlSnapshot& snapshot, uint16_t page) {
    const auto& layout = *snapshot.modulation.layout;
    const bool routes = page == SLATE_PARAMETER_PAGE_MOD_ROUTES;
    auto& cursor = routes ? family_cursor_[timbre_][SLATE_PARAMETER_FAMILY_MOD_ROUTE] : family_cursor_[timbre_][SLATE_PARAMETER_FAMILY_MOD_SEQUENCE_STEP];
    const uint8_t count = routes ? SLATE_MODULATION_ROUTE_COUNT : SLATE_MODULATION_SEQUENCE_STEP_COUNT;
    if (event.control == first_encoder) {
        cursor = static_cast<uint8_t>(bounded_selection(cursor, event.value, 0, count - 1));
        return PanelAction::redraw;
    }
    const uint8_t route = family_cursor_[timbre_][SLATE_PARAMETER_FAMILY_MOD_ROUTE];
    const uint16_t source_parameter = routes ? slate_modulation_route_source_parameters[route] :
        SLATE_PARAMETER_COUNT;
    const uint16_t destination_parameter = routes ? slate_modulation_route_destination_parameters[route] :
        SLATE_PARAMETER_COUNT;
    const uint16_t depth_parameter = routes ? slate_modulation_route_depth_parameters[route] :
        SLATE_PARAMETER_COUNT;
    slate_parameter_value source_storage{}, destination_storage{}, current_storage{};
    const auto* source_value = routes ? authored_value(snapshot, config, source_parameter, source_storage) : nullptr;
    const auto* destination_value = routes ? authored_value(snapshot, config, destination_parameter, destination_storage) : nullptr;
    const int32_t source = source_value == nullptr ? SLATE_MODULATION_SOURCE_COUNT : source_value->discrete;
    const int32_t destination = destination_value == nullptr ?
        SLATE_MODULATION_DESTINATION_COUNT : destination_value->discrete;
    slate_parameter_value algo_storage{};
    const auto* algo_val = layout.engine_mask == SLATE_PARAMETER_ENGINE_FM ?
        authored_value(snapshot, config, SLATE_PARAMETER_ENGINE_FM_ALGORITHM, algo_storage) : nullptr;
    const auto* algorithm = algo_val == nullptr ? nullptr : slate::fm_algorithm_choice(algo_val->discrete);
    const uint16_t parameter = routes ? modulation_route_parameter(cursor, event.control) :
        event.control == second_encoder ? slate_modulation_sequence_step_parameters[cursor] :
        SLATE_PARAMETER_COUNT;
    if (parameter >= SLATE_PARAMETER_COUNT) return PanelAction::none;
    const auto* current = authored_value(snapshot, config, parameter, current_storage);
    if (current == nullptr) return PanelAction::none;
    const auto& descriptor = slate_parameters[parameter];
    const int32_t detents = accelerated_detents(event, parameter, synthesis.sound_incarnation(timbre_));
    slate_parameter_value value = *current;
    if (routes && (parameter == source_parameter || parameter == destination_parameter)) {
        rejected_ = !step_modulation_selector(parameter, detents, layout.engine_mask, source, destination,
                                              parameter == source_parameter, algorithm, value);
    } else {
        rejected_ = !step_value(parameter, detents, value);
        if (!rejected_ && routes && parameter == depth_parameter && value.continuous != 0 &&
            !slate::modulation_route_available_for_algorithm(layout.engine_mask, source, destination, algorithm))
            rejected_ = true;
    }
    if (!rejected_) {
        if (native_value(descriptor, value) != native_value(descriptor, *current)) edit();
        submit_edit(synthesis, config, parameter, value, 0);
    }
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::turn_engine_choice(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                                         PanelEditObserver edit, uint16_t parameter) {
    if (synthesis.binding_transition_pending(timbre_) && edit.notify == nullptr) return PanelAction::redraw;
    slate_parameter_value choice{};
    if (!synthesis.engine_selection(timbre_, choice)) return PanelAction::none;
    const auto generation = synthesis.sound_incarnation(timbre_);
    if (engine_choice_ != no_engine_choice && !engine_choice_submitted_ &&
        engine_choice_generation_ == generation) choice.discrete = engine_choice_;
    const int32_t direction = event.value > 0 ? 1 : -1;
    const auto count = static_cast<int32_t>(slate_parameters[parameter].choice_count);
    int32_t detents = event.value;
    for (int32_t next = choice.discrete + direction; detents != 0 && next >= 0 && next < count; next += direction) {
        if (!synthesis.engine_choice_available(static_cast<uint32_t>(next))) continue;
        choice.discrete = next;
        detents -= direction;
    }
    slate_parameter_value active{};
    synthesis.engine_selection(timbre_, active);
    engine_choice_ = choice.discrete == active.discrete ? no_engine_choice : choice.discrete;
    engine_choice_generation_ = generation;
    engine_choice_submitted_ = false;
    rejected_ = false;
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::turn_required_bank(const slate_panel_event& event,
                                                         const SynthesisRuntime& synthesis, PanelConfig config,
                                                         const ControlSnapshot& snapshot, uint16_t parameter,
                                                         int8_t bank_slot) {
    if (synthesis.binding_transition_pending(timbre_)) return PanelAction::redraw;
    const auto generation = synthesis.sound_incarnation(timbre_);
    const auto original = engine_bank(snapshot, static_cast<uint8_t>(bank_slot)).number;
    const auto highlighted = bank_choice_.active && bank_choice_.binding_generation == generation &&
        bank_choice_.parameter == parameter && bank_choice_.original == original
        ? bank_choice_.highlighted : original;
    const auto next = config.banks.directory != nullptr ? config.banks.directory->neighbor(highlighted, event.value) :
        static_cast<uint8_t>(bounded_selection(highlighted, event.value, 0, UINT8_MAX));
    const bool refresh = (config.banks.stale_lanes & bank_slot_mask(bank_slot)) != 0;
    bank_choice_ = next == original && !refresh ? BankChoice{} :
        BankChoice{generation, parameter, original, next, true};
    bank_busy_ = bank_failed_ = rejected_ = false;
    return PanelAction::redraw;
}

/* The page's field set follows A's selector value, never a morph blend. */
slate_parameter_gesture slate::SoundPanel::selected_gesture(const ControlSnapshot& snapshot, PanelConfig config,
                                                            uint16_t page) const {
    const auto selector = slate_parameter_pages[page].alternate_selector;
    if (selector >= SLATE_PARAMETER_COUNT) return SLATE_PARAMETER_GESTURE_TURN;
    slate_parameter_value storage{};
    const auto* value = authored_value(snapshot, config, selector, storage);
    if (value == nullptr || value->discrete == 0) return SLATE_PARAMETER_GESTURE_TURN;
    return value->discrete == 1 ? SLATE_PARAMETER_GESTURE_ALTERNATE : SLATE_PARAMETER_GESTURE_THIRD;
}

/* Panel values follow working sound A; while morph is active the published controls hold a blend. */
slate::PreparedControls slate::SoundPanel::display_controls(const ControlSnapshot& snapshot, PanelConfig config) const {
    return config.morph != nullptr ? config.morph->editable_view(timbre_, snapshot) : snapshot.view();
}

const slate_parameter_value* slate::SoundPanel::authored_value(const ControlSnapshot& snapshot, PanelConfig config,
                                                                 uint32_t parameter,
                                                                 slate_parameter_value& storage) const {
    if (parameter < SLATE_PARAMETER_COUNT &&
        slate_parameters[parameter].midi_scope == SLATE_PARAMETER_MIDI_SCOPE_TIMBRE &&
        config.morph != nullptr && config.morph->active_for_audio(timbre_) &&
        config.morph->read_authored_parameter(timbre_, parameter, storage)) {
        if (slate::parameter_inactive(display_controls(snapshot, config), parameter)) return nullptr;
        if (!slate::bank_enables(slate::engine_bank_fields(snapshot.modulation.engine_id),
                                 snapshot.prepared, parameter))
            return nullptr;
        return &storage;
    }
    return available_parameter(snapshot, parameter);
}

slate::ControlStageStatus slate::SoundPanel::apply_timbre_edit(SynthesisRuntime& synthesis, PanelConfig config,
                                                               uint32_t parameter,
                                                               slate_parameter_value value,
                                                               const UtilityFilterPrepared* utility) {
    if (parameter < SLATE_PARAMETER_COUNT &&
        slate_parameters[parameter].midi_scope == SLATE_PARAMETER_MIDI_SCOPE_TIMBRE &&
        config.morph != nullptr && config.morph->blending(timbre_)) {
        const auto* snapshot = edited_controls(synthesis, timbre_);
        const auto slot = snapshot == nullptr ? slate::no_engine_bank :
            slate::engine_bank_slot(snapshot->modulation.engine_id, parameter);
        if (slot == slate::no_engine_bank) {
            return config.morph->edit_authored_parameter(timbre_, parameter, value, utility);
        }
    }
    const auto status = synthesis.set_parameter(timbre_, parameter, value, utility, nullptr, nullptr,
                                                config.banks.stale_lanes);
    if ((status == ControlStageStatus::staged || status == ControlStageStatus::unchanged) &&
        config.morph != nullptr && parameter < SLATE_PARAMETER_COUNT &&
        slate_parameters[parameter].midi_scope == SLATE_PARAMETER_MIDI_SCOPE_TIMBRE) {
        (void)config.morph->edit_authored_parameter(timbre_, parameter, value, utility);
    }
    return status;
}

void slate::SoundPanel::submit_edit(SynthesisRuntime& synthesis, PanelConfig config, uint32_t parameter,
                                    slate_parameter_value value, int8_t direction) {
    if (config.defer_edits) pending_edit_ = {parameter, value, direction, {}};
    else apply_sound_edit(synthesis, config, parameter, value, direction);
}

void slate::SoundPanel::apply_pending_edit(SynthesisRuntime& synthesis, PanelConfig config) {
    if (!edit_pending()) return;
    auto& pending = pending_edit_;
    if (SynthesisRuntime::is_utility_parameter(pending.parameter) && !pending.utility.ready() &&
        !(config.morph != nullptr && config.morph->blending(timbre_))) {
        UtilityFilterRequest request{};
        if (synthesis.utility_request(timbre_, pending.parameter, pending.value.continuous, request) &&
            pending.utility.constrain(request))
            return;
    }
    const auto edit = pending;
    pending_edit_ = {};
    apply_sound_edit(synthesis, config, edit.parameter, edit.value, edit.direction,
                     edit.utility.ready() ? &edit.utility : nullptr);
}

void slate::SoundPanel::apply_sound_edit(SynthesisRuntime& synthesis, PanelConfig config, uint32_t parameter,
                                         slate_parameter_value value, int8_t direction,
                                         const UtilityFilterPrepared* utility) {
    const auto status = slate_parameters[parameter].operation == SLATE_PARAMETER_OPERATION_ENGINE_SELECTION ?
        synthesis.engine_change(timbre_, value, true) :
        apply_timbre_edit(synthesis, config, parameter, value, utility);
    bank_busy_ = status == ControlStageStatus::bank_busy || status == ControlStageStatus::binding_successor_pending;
    rejected_ = !bank_busy_ && status != ControlStageStatus::staged && status != ControlStageStatus::unchanged;
    bank_failed_ = false;
    if (slate_parameters[parameter].operation == SLATE_PARAMETER_OPERATION_ENGINE_SELECTION &&
        status == ControlStageStatus::staged && config.morph != nullptr) {
        config.morph->sync_authored_from_snapshot(timbre_, synthesis, true);
    }
    if ((status != ControlStageStatus::bank_unresolved && status != ControlStageStatus::prepare_pending) ||
        config.load_banks == nullptr) return;
    const auto loading = config.load_banks(config.context, timbre_, parameter, value, direction);
    bank_busy_ = loading == FatStatus::busy;
    bank_failed_ = loading == FatStatus::pending;
    rejected_ = false;
}

uint8_t slate::SoundPanel::shown_banks(const SynthesisRuntime& synthesis, PanelConfig config,
                                       uint8_t (&numbers)[shown_banks_maximum]) const {
    if (view_ != View::editor || show_performance()) return 0;
    const auto* snapshot = edited_controls(synthesis, timbre_);
    if (snapshot == nullptr) return 0;
    const auto values = display_controls(*snapshot, config);
    const auto page = editor_page(snapshot->modulation.layout->engine_mask);
    const auto& fields = slate::engine_bank_fields(snapshot->modulation.engine_id);
    if (page == SLATE_PARAMETER_PAGE_SOUND_FM_OP_WAVE) {
        const auto member = page_member(page);
        if (member == 0 || member > fields.count) return 0;
        numbers[0] = static_cast<uint8_t>(values.values[fields.values[member - 1u]].discrete);
        return 1;
    }
    if (page != SLATE_PARAMETER_PAGE_SOUND_WT_BANK) return 0;
    for (uint8_t slot = 0; slot < shown_banks_maximum; ++slot)
        numbers[slot] = bank_choice_.active && bank_choice_.parameter == fields.parameters[slot] ?
            bank_choice_.highlighted : static_cast<uint8_t>(values.values[fields.values[slot]].discrete);
    return shown_banks_maximum;
}

bool slate::SoundPanel::performance_value(const SynthesisRuntime& synthesis, uint32_t parameter,
                                           slate_parameter_value& value, const PresetOperation* operation) const {
    const auto& linear = synthesis.sequencer();
    if (parameter == SLATE_PARAMETER_TRANSPORT_COMMAND) {
        value.discrete = static_cast<int32_t>(command_);
        return true;
    }
    if (parameter == SLATE_PARAMETER_TRANSPORT_STATUS) {
        value.discrete = static_cast<int32_t>(synthesis.transport().state());
        return true;
    }
    if (parameter == SLATE_PARAMETER_EUCLIDEAN_STEP_INDEX || parameter == SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION ||
        parameter == SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY) {
        EuclideanSettings settings{};
        if (!linear.euclidean_source(timbre_) || !linear.euclidean_settings(timbre_, settings) ||
            (parameter == SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY && !linear.euclidean_direct_mode(timbre_)))
            return false;
        const auto step = euclidean_step(settings);
        value.discrete = parameter == SLATE_PARAMETER_EUCLIDEAN_STEP_INDEX ? step + 1 :
                         parameter == SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION ? settings.conditions[step] :
                                                                                 settings.velocities[step];
        return true;
    }
    if (linear.acid_mode(timbre_)) {
        const auto* resident = synthesis.acid_resident(timbre_);
        switch (parameter) {
        case SLATE_PARAMETER_EUCLIDEAN_STEPS:
        case SLATE_PARAMETER_EUCLIDEAN_PULSES:
        case SLATE_PARAMETER_EUCLIDEAN_ROTATION:
        case SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK:
        case SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION:
            return linear.euclidean_source(timbre_) && linear.read_setting(timbre_, parameter, value);
        case SLATE_PARAMETER_LINEAR_DIVISION:
        case SLATE_PARAMETER_LINEAR_GATE_PERCENT:
        case SLATE_PARAMETER_EUCLIDEAN_MUTE:
        case SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM:
            return false;
        case SLATE_PARAMETER_ACID_ROOT:
        case SLATE_PARAMETER_ACID_PLAYING_SLOT:
            return synthesis.read_performance_setting(timbre_, parameter, value);
        case SLATE_PARAMETER_ACID_SLOT_INDEX:
            if (!acid_editor(resident)) return false;
            value.discrete = static_cast<int32_t>(resident->editor.slot) + 1;
            return true;
        case SLATE_PARAMETER_ACID_PITCH_INDEX:
            value.discrete = static_cast<int32_t>(acid_pitch_position_[timbre_]) + 1;
            return acid_editor(resident);
        case SLATE_PARAMETER_ACID_TIME_INDEX:
            value.discrete = static_cast<int32_t>(acid_time_position_[timbre_]) + 1;
            return acid_editor(resident);
        case SLATE_PARAMETER_ACID_PITCH_NOTE:
        case SLATE_PARAMETER_ACID_PITCH_OCTAVE:
        case SLATE_PARAMETER_ACID_PITCH_ACCENT:
        case SLATE_PARAMETER_ACID_PITCH_SLIDE: {
            if (!acid_editor(resident)) return false;
            const auto position = acid_pitch_position_[timbre_];
            uint8_t packed = resident->payloads[resident->editor.slot].pitch[position];
            if (acid_pitch_draft_matches(*resident, position)) packed = resident->pitch_draft.value;
            if (parameter == SLATE_PARAMETER_ACID_PITCH_NOTE)
                value.discrete = packed & acid_pitch_note_mask;
            else if (parameter == SLATE_PARAMETER_ACID_PITCH_OCTAVE)
                value.discrete = (packed >> acid_pitch_octave_shift) & acid_pitch_octave_mask;
            else if (parameter == SLATE_PARAMETER_ACID_PITCH_ACCENT)
                value.discrete = (packed >> acid_pitch_accent_shift) & acid_pitch_boolean_mask;
            else value.discrete = (packed >> acid_pitch_slide_shift) & acid_pitch_boolean_mask;
            return true;
        }
        case SLATE_PARAMETER_ACID_TIME_KIND:
        case SLATE_PARAMETER_ACID_TIME_CONDITION: {
            if (!acid_editor(resident)) return false;
            const auto position = acid_time_position_[timbre_];
            const auto packed = acid_time_draft_matches(*resident, position) ? resident->time_draft.value :
                resident->payloads[resident->editor.slot].timing[position];
            value.discrete = parameter == SLATE_PARAMETER_ACID_TIME_KIND ? packed_step_kind(packed) :
                                                                           packed_step_condition(packed);
            return true;
        }
        default:
            return synthesis.read_performance_setting(timbre_, parameter, value) ||
                   linear.read_setting(timbre_, parameter, value);
        }
    }
    const auto owner = linear.capture_owner();
    slate_parameter_value trigger{};
    (void)linear.read_setting(timbre_, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger);
    const bool euclidean_mode = linear.euclidean_source(timbre_);
    const bool standalone_root = linear.euclidean_direct_mode(timbre_) ||
        (linear.linear_mode(timbre_) && trigger.discrete != SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE);
    switch (parameter) {
    case SLATE_PARAMETER_LINEAR_DIVISION:
        return linear.linear_mode(timbre_) && linear.read_setting(timbre_, parameter, value);
    case SLATE_PARAMETER_LINEAR_GATE_PERCENT:
        return linear.enabled(timbre_) && linear.read_setting(timbre_, parameter, value);
    case SLATE_PARAMETER_SEQUENCER_TRIGGER:
        return linear.linear_mode(timbre_) && linear.read_setting(timbre_, parameter, value);
    case SLATE_PARAMETER_LINEAR_RECORD_ROOT:
        return linear.linear_mode(timbre_) && linear.read_setting(timbre_, parameter, value);
    case SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT:
    case SLATE_PARAMETER_LINEAR_LATCH:
        return standalone_root && linear.read_setting(timbre_, parameter, value);
    case SLATE_PARAMETER_EUCLIDEAN_STEPS:
    case SLATE_PARAMETER_EUCLIDEAN_PULSES:
    case SLATE_PARAMETER_EUCLIDEAN_ROTATION:
    case SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK:
    case SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION:
        return euclidean_mode && linear.read_setting(timbre_, parameter, value);
    case SLATE_PARAMETER_EUCLIDEAN_MUTE:
    case SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM:
        return linear.euclidean_direct_mode(timbre_) && linear.read_setting(timbre_, parameter, value);
    case SLATE_PARAMETER_LINEAR_LENGTH:
        value.discrete = linear.length(timbre_);
        return value.discrete != 0;
    case SLATE_PARAMETER_LINEAR_POSITION:
        if (euclidean_mode) {
            value.discrete = linear.euclidean_position(timbre_) + 1;
            return true;
        }
        value.discrete = linear.position(timbre_);
        return value.discrete != 0;
    case SLATE_PARAMETER_LINEAR_CAPTURE_ROOT:
        return (owner == timbre_ || owner == SequencerRuntime::no_capture_owner) &&
               linear.read_setting(timbre_, SLATE_PARAMETER_LINEAR_RECORD_ROOT, value);
    case SLATE_PARAMETER_LINEAR_CAPTURE_LENGTH:
        value.discrete = linear.draft_length();
        return owner == timbre_;
    case SLATE_PARAMETER_LINEAR_CAPTURE_NEXT:
        value.discrete = linear.draft_length() + 1;
        return owner == timbre_ && linear.draft_length() < linear_phrase_capacity;
    case SLATE_PARAMETER_LINEAR_CAPTURE_ACTION: {
        const auto choices = capture_choices(synthesis, timbre_);
        value.discrete = capture_selection(record_action_, choices);
        return choices.available;
    }
    case SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION:
        value.discrete = structure_action_;
        return linear.accepted_phrase(timbre_) != nullptr;
    case SLATE_PARAMETER_LINEAR_STRUCTURE_LENGTH: {
        const auto* phrase = linear.accepted_phrase(timbre_);
        value.discrete = phrase != nullptr ? phrase->length : 0;
        return true;
    }
    case SLATE_PARAMETER_LINEAR_STEP_INDEX:
    case SLATE_PARAMETER_LINEAR_STEP_KIND:
    case SLATE_PARAMETER_LINEAR_STEP_OFFSET:
    case SLATE_PARAMETER_LINEAR_STEP_VELOCITY:
    case SLATE_PARAMETER_LINEAR_STEP_CONDITION: {
        const auto* phrase = linear.accepted_phrase(timbre_);
        if (phrase == nullptr) return false;
        const bool dirty = operation != nullptr && operation->phrase_draft_dirty();
        const auto index = dirty ? edit_step_index_ : edit_index(*phrase, edit_index_[timbre_]);
        const auto step = dirty ? edit_draft_ : phrase->steps[index];
        if (parameter == SLATE_PARAMETER_LINEAR_STEP_INDEX) value.discrete = index + 1;
        else if (parameter == SLATE_PARAMETER_LINEAR_STEP_KIND) value.discrete = static_cast<int32_t>(step.kind);
        else {
            if (step.kind != LinearStepKind::note) return false;
            value.discrete = parameter == SLATE_PARAMETER_LINEAR_STEP_OFFSET ? step.offset :
                             parameter == SLATE_PARAMETER_LINEAR_STEP_VELOCITY ? step.velocity : step.condition;
        }
        return true;
    }
    default:
        return synthesis.read_performance_setting(timbre_, parameter, value) ||
               synthesis.transport().read_setting(parameter, value);
    }
}

slate::FatStatus slate::SoundPanel::pattern_action(PanelConfig config, PatternPanelRequest request,
                                                    uint32_t now_us) {
    if (config.pattern_action == nullptr) return FatStatus::unsupported;
    const auto result = config.pattern_action(config.context, request, now_us);
    pattern_library(request.kind).status = result;
    return result;
}

void slate::SoundPanel::cancel_pattern_confirmation(PanelConfig config, preset::Kind kind, uint32_t now_us,
                                                    bool job_confirming) {
    auto& library = pattern_library(kind);
    if (!library.confirming && !job_confirming) return;
    PatternPanelRequest cancel{};
    cancel.action = PatternPanelAction::cancel;
    cancel.kind = kind;
    (void)pattern_action(config, cancel, now_us);
    library.confirming = false;
}

void slate::SoundPanel::release_pattern_library(PanelConfig config, preset::Kind kind, uint32_t now_us,
                                                bool job_confirming) {
    cancel_pattern_confirmation(config, kind, now_us, job_confirming);
    auto& library = pattern_library(kind);
    library.confirmation = {};
    library.status = FatStatus::ready;
}

slate::FatStatus slate::SoundPanel::preview_pattern(PanelConfig config, uint32_t now_us, preset::Kind kind,
                                                     uint8_t resident_slot, preset::CatalogAddress catalog) {
    PatternPanelRequest request{};
    request.action = PatternPanelAction::preview;
    request.kind = kind;
    request.timbre = timbre_;
    request.resident_slot = resident_slot;
    request.catalog = catalog;
    return pattern_action(config, request, now_us);
}

slate::PanelAction slate::SoundPanel::select_pattern_catalog(PanelConfig config, preset::Kind kind,
                                                             uint8_t resident_slot, preset::CatalogAddress catalog,
                                                             uint32_t now_us) {
    auto& library = pattern_library(kind);
    if (catalog == preset::CatalogAddress{library.bank, library.slot}) return PanelAction::redraw;
    cancel_pattern_confirmation(config, kind, now_us);
    library.confirmation = {};
    library.status = FatStatus::ready;
    const auto preview = preview_pattern(config, now_us, kind, resident_slot, catalog);
    if (preview != FatStatus::busy) {
        library.bank = catalog.bank;
        library.slot = catalog.slot;
    }
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::turn_pattern_library(const slate_panel_event& event, PanelConfig config,
                                                         preset::Kind kind, uint8_t resident_slot) {
    auto& library = pattern_library(kind);
    if (event.control == first_encoder) {
        if (perf_held_ && (library.action == PatternPanelAction::save_as ||
                           library.action == PatternPanelAction::rename)) {
            const auto name_length = field_length(library.name.text, preset::pattern_name_bytes);
            const auto last_cursor = name_length < preset::pattern_name_bytes ? name_length :
                preset::pattern_name_bytes - 1u;
            library.name_cursor = static_cast<uint8_t>(bounded_selection(library.name_cursor, event.value, 0,
                static_cast<int32_t>(last_cursor)));
            return PanelAction::redraw;
        }
        const auto slot = static_cast<uint8_t>(bounded_selection(library.slot,
            accelerated_detents(event, slot_browse), 1,
            static_cast<int32_t>(preset::slot_max)));
        return select_pattern_catalog(config, kind, resident_slot, {library.bank, slot}, event.capture_us);
    }
    if (event.control == fourth_encoder) {
        const auto bank = static_cast<uint8_t>(bounded_selection(library.bank, event.value, 0,
            static_cast<int32_t>(preset::bank_count - 1)));
        return select_pattern_catalog(config, kind, resident_slot, {bank, library.slot}, event.capture_us);
    }
    if (event.control == second_encoder) {
        cancel_pattern_confirmation(config, kind, event.capture_us);
        const auto next = bounded_selection(static_cast<int32_t>(library.action), event.value,
            static_cast<int32_t>(PatternPanelAction::load), static_cast<int32_t>(PatternPanelAction::working));
        if (next != static_cast<int32_t>(library.action)) {
            library.confirmation = {};
            library.status = FatStatus::ready;
        }
        library.action = static_cast<PatternPanelAction>(next);
        if (library.action == PatternPanelAction::rename && config.pattern_status != nullptr) {
            PatternPanelStatus source{};
            if (config.pattern_status(config.context, kind, timbre_, resident_slot, source) &&
                source.preview == preset::CatalogAddress{library.bank, library.slot}) {
                library.name = source.catalog_name;
                library.name_cursor = 0;
            }
        }
        return PanelAction::redraw;
    }
    if (event.control == third_encoder && (library.action == PatternPanelAction::save_as ||
                                library.action == PatternPanelAction::rename)) {
        cancel_pattern_confirmation(config, kind, event.capture_us);
        auto* text = library.name.text;
        const auto cursor = library.name_cursor;
        if (cursor >= preset::pattern_name_bytes) return PanelAction::redraw;
        const bool appending = text[cursor] == 0;
        const char empty_base = static_cast<char>(preset::name_min_char(cursor) - 1);
        text[cursor] = preset::step_name_char(cursor, text[cursor], event.value, empty_base);
        if (appending) text[cursor + 1u] = 0;
        return PanelAction::redraw;
    }
    return PanelAction::none;
}

bool slate::SoundPanel::library_resident(preset::Kind kind, const SynthesisRuntime& synthesis,
                                         uint8_t& resident_slot) const {
    resident_slot = 0;
    if (kind == preset::Kind::acid_pattern) {
        const auto* resident = synthesis.acid_resident(timbre_);
        if (!acid_editor(resident)) return false;
        resident_slot = resident->editor.slot;
    }
    return true;
}

slate::PanelAction slate::SoundPanel::push_pattern_library(PanelConfig config, preset::Kind kind,
                                                         uint8_t resident_slot, uint32_t now_us) {
    auto& library = pattern_library(kind);
    PatternPanelRequest request{};
    if (library_awaits_confirmation(config, kind, resident_slot)) {
        request = library.confirmation;
        request.confirmed = true;
    } else {
        request.action = library.action;
        request.kind = kind;
        request.timbre = timbre_;
        request.resident_slot = resident_slot;
        request.catalog = {library.bank, library.slot};
        std::memcpy(request.name, library.name.text, sizeof(request.name));
        library.confirmation = request;
    }
    library.status = pattern_action(config, request, now_us);
    library.confirming = library.status == FatStatus::confirmation;
    rejected_ = library.status == FatStatus::stale || library.status == FatStatus::range ||
                library.status == FatStatus::write_fail || library.status == FatStatus::io;
    return PanelAction::redraw;
}

bool slate::SoundPanel::library_awaits_confirmation(PanelConfig config, preset::Kind kind,
                                                    uint8_t resident_slot) const {
    const auto& library = pattern_library(kind);
    if (library.confirming) return true;
    PatternPanelStatus status{};
    return config.pattern_status != nullptr &&
           config.pattern_status(config.context, kind, timbre_, resident_slot, status) &&
           status.status == FatStatus::confirmation &&
               status.preview == preset::CatalogAddress{library.bank, library.slot};
}

void slate::SoundPanel::render_pattern_library(ApplicationStatus& display, PanelConfig config,
                                              const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t resident_slot,
                                              bool have_resident) const {
    const auto& library = pattern_library(kind);
    const auto field = [&](uint8_t encoder, const char* label, const char* text) {
        render_encoder_text(display.cells, encoder, label, text);
    };
    PatternPanelStatus status{};
    const bool have_status = config.pattern_status != nullptr && have_resident &&
        config.pattern_status(config.context, kind, timbre_, resident_slot, status);
    const preset::CatalogAddress selected{library.bank, library.slot};
    const bool matching_preview = have_status && status.preview == selected;
    char value[sizeof("4294967295")]{};
    write_decimal_text(library.slot, value);
    field(first_encoder, "SLOT", value);
    char bank[bank_digits + 1]{};
    write_bank_number(library.bank, bank);
    field(fourth_encoder, "BANK", bank);
    static constexpr const char* const action_names[] = {"PREV", "LOAD", "SAVE", "SAVE+", "RENAM", "DEL", "WORK", "CANC"};
    const auto action_index = static_cast<uint8_t>(library.action);
    field(second_encoder, "ACT", action_index < sizeof(action_names) / sizeof(action_names[0]) ?
          action_names[action_index] : unavailable_value);
    const bool name_action = library.action == PatternPanelAction::save_as ||
        library.action == PatternPanelAction::rename;
    const auto operation_status = library.status == FatStatus::busy ? FatStatus::busy :
        matching_preview ? status.status : library.status;
    const bool matching_load_request = library.confirmation.action == PatternPanelAction::load &&
        library.confirmation.kind == kind &&
        library.confirmation.timbre == timbre_ && library.confirmation.resident_slot == resident_slot &&
        library.confirmation.catalog == selected;
    const bool loading_selection = library.action == PatternPanelAction::load && matching_load_request &&
        matching_preview && operation_status == FatStatus::pending;
    const bool playback_selected = status.playback_active || status.playback_queued;
    const bool loaded_selection = library.action == PatternPanelAction::load && matching_load_request &&
        matching_preview && status.status == FatStatus::loaded &&
        status.linked && status.catalog == selected && !status.dirty && status.media_current && playback_selected;
    if (name_action) {
        const auto cursor = library.name_cursor < preset::pattern_name_bytes ? library.name_cursor : 0u;
        const char character[] = {library.name.text[cursor] ? library.name.text[cursor] : name_cursor_placeholder, 0};
        field(third_encoder, "CHAR", character);
    } else field(third_encoder, "STAT", pattern_library_status(operation_status));
    const bool settled = operation_status != FatStatus::ready && operation_status != FatStatus::loaded &&
        operation_status != FatStatus::located && operation_status != FatStatus::pending &&
        operation_status != FatStatus::confirmation;

    if (library.confirming || operation_status == FatStatus::confirmation) {
        write_display_row(display.cells, help_row, "PUSH=OK MENU=CANCEL");
    } else if (library.status == FatStatus::busy) {
        write_display_row(display.cells, help_row, "BUSY; PUSH TO RETRY");
    } else if (loading_selection) {
        write_display_row(display.cells, help_row, "LOADING");
    } else if (loaded_selection && !name_action) {
        const auto transport_state = synthesis.transport().state();
        if (transport_state == TransportState::stopped)
            write_display_row(display.cells, help_row, "READY: START TRANSP");
        else if (transport_state == TransportState::waiting || transport_state == TransportState::lost)
            write_display_row(display.cells, help_row, "LOADED: WAIT CLOCK");
        else if (status.playback_queued)
            write_display_row(display.cells, help_row, "LOADED: QUEUED");
        else {
            slate_parameter_value trigger{};
            if (kind == preset::Kind::linear_pattern &&
                synthesis.sequencer().read_setting(timbre_, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger) &&
                trigger.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE)
                write_display_row(display.cells, help_row, "LOADED: CHECK TRIG");
            else write_display_row(display.cells, help_row, "LOADED: PLAYBACK SET");
        }
    } else if (name_action) {
        StatusLine line{};
        (void)line.append(library.name.text[0] ? library.name.text : unavailable_value);
        if (settled) (void)line.append(pattern_library_status(operation_status), true);
        write_display_row(display.cells, help_row, line.text);
    } else if (matching_preview) {
        StatusLine line{};
        (void)line.append(status.catalog_name.text);
        if (status.linked && status.catalog == selected) {
            (void)line.append(status.dirty ? "DIRTY" : "CLEAN", true);
            (void)line.append(status.media_current ? "MEDIA" : "STALE", true);
        } else (void)line.append("NO SOURCE", true);
        write_display_row(display.cells, help_row, line.text);
    } else {
        write_display_row(display.cells, help_row, "E1 SLOT");
    }
}

slate::PanelAction slate::SoundPanel::turn_acid_performance(const slate_panel_event& event,
                                                             SynthesisRuntime& synthesis,
                                                             PanelEditObserver edit) {
    const auto page = performance_page(sequence_page_filter(synthesis.sequencer()));
    const auto* resident = synthesis.acid_resident(timbre_);
    if (resident == nullptr) return PanelAction::none;

    if (page == SLATE_PARAMETER_PAGE_SEQ_ACID_SETUP && event.control == fourth_encoder) {
        const int32_t selected = static_cast<int32_t>(acid_setup_action_[timbre_]);
        acid_setup_action_[timbre_] = static_cast<AcidSetupAction>(bounded_selection(
            selected, event.value, static_cast<int32_t>(AcidSetupAction::queue),
            static_cast<int32_t>(AcidSetupAction::clear)));
        rejected_ = false;
        return PanelAction::redraw;
    }

    const auto* snapshot = edited_controls(synthesis, timbre_);
    const uint8_t engine_mask = snapshot == nullptr ? SLATE_PARAMETER_ENGINE_ACID :
        snapshot->modulation.layout->engine_mask;
    const auto* binding = field_binding(page, engine_mask, event.control);
    if (binding == nullptr || binding->read_only) return PanelAction::none;

    const auto parameter = binding->parameter_index;
    slate_parameter_value current{};
    slate_parameter_value value{};
    if (!performance_value(synthesis, parameter, current)) {
        rejected_ = true;
        return PanelAction::redraw;
    }
    value = current;
    if (parameter == SLATE_PARAMETER_SEQUENCER_TRIGGER) {
        if (event.value % acid_trigger_toggle_period == 0) return PanelAction::redraw;
        value.discrete = current.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK ?
            SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN : SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK;
    } else if (!step_value(parameter, accelerated_detents(event, parameter, synthesis.sound_incarnation(timbre_)), value)) {
        rejected_ = true;
        return PanelAction::redraw;
    }
    rejected_ = false;
    if (native_value(slate_parameters[parameter], current) == native_value(slate_parameters[parameter], value))
        return PanelAction::redraw;

    if (parameter == SLATE_PARAMETER_LINEAR_MODE || parameter == SLATE_PARAMETER_SEQUENCER_TRIGGER) {
        const bool accepted = synthesis.set_linear_setting(timbre_, parameter, value);
        rejected_ = !accepted;
        if (accepted) edit();
        return PanelAction::redraw;
    }

    if (parameter == SLATE_PARAMETER_ACID_PITCH_INDEX || parameter == SLATE_PARAMETER_ACID_TIME_INDEX) {
        const bool pitch = parameter == SLATE_PARAMETER_ACID_PITCH_INDEX;
        const auto& draft = pitch ? resident->pitch_draft : resident->time_draft;
        if (draft.active) {
            rejected_ = true;
            return PanelAction::redraw;
        }
        if (pitch) acid_pitch_position_[timbre_] = static_cast<uint8_t>(value.discrete - 1);
        else acid_time_position_[timbre_] = static_cast<uint8_t>(value.discrete - 1);
        return PanelAction::redraw;
    }

    if (parameter == SLATE_PARAMETER_ACID_SLOT_INDEX) {
        if (resident->pitch_draft.active || resident->time_draft.active) {
            rejected_ = true;
            return PanelAction::redraw;
        }
        PatternRevision expected{};
        const auto slot = static_cast<uint8_t>(value.discrete - 1);
        if (!synthesis.acid_slot_revision(timbre_, slot, expected) ||
            !synthesis.select_acid_editor_slot(timbre_, expected)) rejected_ = true;
        return PanelAction::redraw;
    }

    if (parameter == SLATE_PARAMETER_ACID_PITCH_NOTE || parameter == SLATE_PARAMETER_ACID_PITCH_OCTAVE ||
        parameter == SLATE_PARAMETER_ACID_PITCH_ACCENT || parameter == SLATE_PARAMETER_ACID_PITCH_SLIDE) {
        const auto position = acid_pitch_position_[timbre_];
        if (!resident->pitch_draft.active && !synthesis.begin_acid_pitch_draft(timbre_, position)) {
            rejected_ = true;
            return PanelAction::redraw;
        }
        if (!synthesis.set_acid_pitch_draft(timbre_, parameter, value)) rejected_ = true;
        return PanelAction::redraw;
    }

    if (parameter == SLATE_PARAMETER_ACID_TIME_KIND || parameter == SLATE_PARAMETER_ACID_TIME_CONDITION) {
        const auto position = acid_time_position_[timbre_];
        if (!resident->time_draft.active && !synthesis.begin_acid_time_draft(timbre_, position)) {
            rejected_ = true;
            return PanelAction::redraw;
        }
        if (!synthesis.set_acid_time_draft(timbre_, parameter, value)) rejected_ = true;
        return PanelAction::redraw;
    }

    bool accepted = false;
    if (parameter == SLATE_PARAMETER_ACID_ROOT) {
        accepted = synthesis.set_linear_setting(timbre_, parameter, value);
    } else if (parameter == SLATE_PARAMETER_ACID_LENGTH || parameter == SLATE_PARAMETER_ACID_METER ||
               parameter == SLATE_PARAMETER_ACID_GRID) {
        PatternRevision expected{};
        accepted = resident->editor.valid && synthesis.acid_slot_revision(timbre_, resident->editor.slot, expected) &&
                   synthesis.edit_acid_pattern_field(timbre_, expected, 0, parameter, value);
    }
    rejected_ = !accepted;
    if (accepted) edit();
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::push_acid_performance(SynthesisRuntime& synthesis,
                                                             PanelEditObserver edit) {
    const auto page = performance_page(sequence_page_filter(synthesis.sequencer()));
    const auto* resident = synthesis.acid_resident(timbre_);
    if (resident == nullptr) return PanelAction::none;
    rejected_ = false;

    if (page == SLATE_PARAMETER_PAGE_SEQ_ACID_PITCH || page == SLATE_PARAMETER_PAGE_SEQ_ACID_MODIFIERS) {
        if (!resident->pitch_draft.active) return PanelAction::redraw;
        const bool changed = resident->pitch_draft.value != resident->pitch_draft.original;
        rejected_ = !synthesis.commit_acid_pitch_draft(timbre_);
        if (!rejected_) {
            if (changed) edit();
            acid_pitch_position_[timbre_] = static_cast<uint8_t>(
                (acid_pitch_position_[timbre_] + 1u) % acid_pitch_position_capacity);
        }
        return PanelAction::redraw;
    }
    if (page == SLATE_PARAMETER_PAGE_SEQ_ACID_TIME) {
        if (!resident->time_draft.active) return PanelAction::redraw;
        const bool changed = resident->time_draft.value != resident->time_draft.original;
        rejected_ = !synthesis.commit_acid_time_draft(timbre_);
        if (!rejected_) {
            if (changed) edit();
            acid_time_position_[timbre_] = static_cast<uint8_t>(
                (acid_time_position_[timbre_] + 1u) % acid_timing_position_capacity);
        }
        return PanelAction::redraw;
    }
    if (page != SLATE_PARAMETER_PAGE_SEQ_ACID_SETUP) return PanelAction::redraw;

    if (resident->pitch_draft.active || resident->time_draft.active) {
        rejected_ = true;
        return PanelAction::redraw;
    }
    PatternRevision expected{};
    const bool selected = resident->editor.valid &&
        synthesis.acid_slot_revision(timbre_, resident->editor.slot, expected);
    bool accepted = false;
    switch (acid_setup_action_[timbre_]) {
    case AcidSetupAction::queue:
        accepted = selected && synthesis.queue_acid_slot(timbre_, expected);
        break;
    case AcidSetupAction::requeue:
        accepted = selected && synthesis.requeue_acid_slot(timbre_, expected);
        break;
    case AcidSetupAction::cancel:
        accepted = resident->queued.valid && synthesis.cancel_acid_queue(timbre_, resident->queued);
        break;
    case AcidSetupAction::clear:
        accepted = selected && synthesis.clear_acid_working_slot(timbre_, expected);
        if (accepted) edit();
        break;
    }
    rejected_ = !accepted;
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::turn_performance(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                                       PanelEditObserver edit, PanelConfig config) {
    const auto pages = sequence_page_filter(synthesis.sequencer());
    const auto page = performance_page(pages);
    if (library_page(page)) {
        const auto kind = library_page_kind(page);
        uint8_t resident_slot{};
        return library_resident(kind, synthesis, resident_slot) ?
            turn_pattern_library(event, config, kind, resident_slot) : PanelAction::none;
    }
    if (acid_owned_page(pages, page)) return turn_acid_performance(event, synthesis, edit);
    if (discard_owner_ != SequencerRuntime::no_capture_owner) return PanelAction::none;
    const auto* binding = field_binding(page, 0, event.control);
    slate_parameter_value value{};
    if (binding == nullptr || binding->read_only ||
        !performance_value(synthesis, binding->parameter_index, value, config.operation))
        return PanelAction::none;
    const auto parameter = binding->parameter_index;
    const auto previous = value.discrete;
    if (parameter == SLATE_PARAMETER_LINEAR_CAPTURE_ACTION && capture_choices(synthesis, timbre_).first == CaptureAction::arm)
        return PanelAction::none;
    rejected_ = ((parameter == SLATE_PARAMETER_LINEAR_STEP_INDEX ||
                  parameter == SLATE_PARAMETER_LINEAR_STRUCTURE_LENGTH) &&
                 config.operation != nullptr && config.operation->phrase_draft_dirty()) ||
        !step_value(parameter, accelerated_detents(event, parameter, synthesis.sound_incarnation(timbre_)), value);
    if (rejected_) return PanelAction::redraw;

    switch (parameter) {
    case SLATE_PARAMETER_TRANSPORT_COMMAND:
        command_ = static_cast<TransportCommand>(value.discrete);
        break;
    case SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO:
        rejected_ = !synthesis.set_transport_setting(parameter, value, event.capture_us);
        if (!rejected_ && value.discrete != previous) edit();
        break;
    case SLATE_PARAMETER_TRANSPORT_LAUNCH:
        rejected_ = !config.settings.write(timbre_, parameter, value, event.capture_us);
        break;
    case SLATE_PARAMETER_EUCLIDEAN_STEP_INDEX:
        euclidean_step_[timbre_] = static_cast<uint8_t>(value.discrete - 1);
        break;
    case SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION:
    case SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY: {
        EuclideanSettings settings{};
        rejected_ = !synthesis.sequencer().euclidean_settings(timbre_, settings) ||
                    !synthesis.edit_euclidean_step(timbre_, euclidean_step(settings), parameter, value);
        if (!rejected_) edit();
        break;
    }
    case SLATE_PARAMETER_LINEAR_CAPTURE_ACTION:
        record_action_ = static_cast<CaptureAction>(capture_selection(static_cast<CaptureAction>(value.discrete),
                                                                     capture_choices(synthesis, timbre_)));
        break;
    case SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION:
        structure_action_ = static_cast<uint8_t>(value.discrete);
        break;
    case SLATE_PARAMETER_LINEAR_STRUCTURE_LENGTH:
        rejected_ = !synthesis.resize_linear_phrase(timbre_, static_cast<uint8_t>(value.discrete));
        if (!rejected_ && value.discrete != previous) edit();
        break;
    case SLATE_PARAMETER_LINEAR_STEP_INDEX: {
        const auto& phrase = *synthesis.sequencer().accepted_phrase(timbre_);
        edit_index_[timbre_] = edit_index(phrase, static_cast<uint8_t>(value.discrete - 1));
        break;
    }
    case SLATE_PARAMETER_LINEAR_STEP_KIND:
    case SLATE_PARAMETER_LINEAR_STEP_OFFSET:
    case SLATE_PARAMETER_LINEAR_STEP_VELOCITY:
    case SLATE_PARAMETER_LINEAR_STEP_CONDITION: {
        if (config.operation == nullptr) return PanelAction::none;
        if (!config.operation->phrase_draft_dirty()) {
            const auto& linear = synthesis.sequencer();
            const auto& phrase = *linear.accepted_phrase(timbre_);
            edit_phrase_identity_ = linear.phrase_identity(timbre_);
            edit_step_index_ = edit_index(phrase, edit_index_[timbre_]);
            edit_original_ = phrase.steps[edit_step_index_];
            edit_draft_ = edit_original_;
        }
        const auto previous_step = edit_draft_;
        rejected_ = !SequencerRuntime::set_step_field(edit_draft_, parameter, value);
        config.operation->update_phrase_draft(!(edit_draft_ == previous_step), !(edit_draft_ == edit_original_));
        break;
    }
    default:
        rejected_ = !synthesis.set_linear_setting(timbre_, parameter, value);
        if (!rejected_ && value.discrete != previous) edit();
        break;
    }
    if (!rejected_ && parameter == SLATE_PARAMETER_LINEAR_MODE && value.discrete != previous) {
        for (uint8_t index = 0; index < library_kind_count; ++index)
            release_pattern_library(config, static_cast<preset::Kind>(preset::pattern_kinds[index].kind),
                                    event.capture_us);
    }
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::push_performance(SynthesisRuntime& synthesis, PanelEditObserver edit,
                                                      PanelConfig config) {
    PresetOperation* operation = config.operation;
    switch (performance_page(sequence_page_filter(synthesis.sequencer()))) {
    case SLATE_PARAMETER_PAGE_SEQ_MODE: {
        slate_parameter_value trigger{};
        if (!synthesis.sequencer().enabled(timbre_) ||
            !synthesis.sequencer().read_setting(timbre_, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger) ||
            trigger.discrete != SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE)
            return PanelAction::none;
        rejected_ = !synthesis.rearm_linear_note(timbre_);
        break;
    }
    case SLATE_PARAMETER_PAGE_SEQ_TIME:
        return PanelAction::none;
    case SLATE_PARAMETER_PAGE_SEQ_TRANSPORT: {
        const auto owner = synthesis.sequencer().capture_owner();
        const bool would_play = command_ == TransportCommand::start ||
            (command_ == TransportCommand::resume && !synthesis.transport().running());
        if (owner != SequencerRuntime::no_capture_owner && would_play && discard_owner_ != owner) {
            discard_owner_ = owner;
        } else {
            if (would_play) edit();
            synthesis.command_transport(command_);
            discard_owner_ = SequencerRuntime::no_capture_owner;
        }
        rejected_ = false;
        break;
    }
    case SLATE_PARAMETER_PAGE_SEQ_RECORD: {
        const auto choices = capture_choices(synthesis, timbre_);
        if (!choices.available) return PanelAction::none;
        const auto action = static_cast<CaptureAction>(capture_selection(record_action_, choices));
        rejected_ = !synthesis.capture_action(timbre_, action);
        if (!rejected_) edit();
        if (!rejected_ && action == CaptureAction::arm) record_action_ = CaptureAction::rest;
        break;
    }
    case SLATE_PARAMETER_PAGE_SEQ_EDIT:
    case SLATE_PARAMETER_PAGE_SEQ_LINEAR_COND: {
        if (operation == nullptr || !operation->phrase_draft_dirty()) return PanelAction::none;
        rejected_ = !synthesis.commit_linear_step(timbre_, edit_step_index_, edit_phrase_identity_,
                                               edit_original_, edit_draft_);
        if (!rejected_) edit();
        operation->clear_phrase_draft_dirty();
        break;
    }
    case SLATE_PARAMETER_PAGE_SEQ_STRUCTURE: {
        if (operation != nullptr && operation->phrase_draft_dirty()) {
            rejected_ = true;
            break;
        }
        const auto* phrase = synthesis.sequencer().accepted_phrase(timbre_);
        if (phrase == nullptr) return PanelAction::none;
        const auto index = edit_index(*phrase, edit_index_[timbre_]);
        bool accepted = false;
        if (structure_action_ == SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_INSERT_BEFORE ||
            structure_action_ == SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_INSERT_AFTER) {
            const bool after = structure_action_ == SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_INSERT_AFTER;
            accepted = synthesis.insert_linear_step(timbre_, index, after);
            if (accepted) edit_index_[timbre_] = static_cast<uint8_t>(index + (after ? 1 : 0));
        } else if (structure_action_ == SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_DELETE) {
            accepted = synthesis.delete_linear_step(timbre_, index);
        }
        if (accepted) {
            const auto* updated = synthesis.sequencer().accepted_phrase(timbre_);
            if (updated != nullptr) edit_index_[timbre_] = edit_index(*updated, edit_index_[timbre_]);
            edit();
        }
        rejected_ = !accepted;
        break;
    }
    default:
        return PanelAction::none;
    }
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::accept(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                             PanelEditObserver edit, PanelConfig config) {
    apply_pending_edit(synthesis, config);
    const auto* snapshot = edited_controls(synthesis, timbre_);
    if (snapshot != nullptr)
        synchronize_editor_layout(snapshot->modulation.layout->engine_mask,
                                  sequence_page_filter(synthesis.sequencer()));
    if (discard_owner_ != synthesis.sequencer().capture_owner())
        discard_owner_ = SequencerRuntime::no_capture_owner;
    // An armed PERF MORPH clear survives only E3 turns and the confirming PUSH.
    if (!(event.kind == SLATE_PANEL_ENCODER_DELTA ? event.control == third_encoder :
          event.control == SLATE_CONTROL_PUSH))
        morph_clear_armed_ = false;
    if (event.kind == SLATE_PANEL_ENCODER_DELTA) {
        if (perf_held_) perf_modified_ = true;
        return turn(event, synthesis, edit, config);
    }
    if (event.kind != SLATE_PANEL_BUTTON_EDGE || !accept_button_edge(event)) return PanelAction::none;
    last_turn_ = {};
    PanelAction action{};
    if (dismiss_performance_draft(event, synthesis, config, action)) return action;
    if (view_ == View::program_name) return press_program_name(event, config);
    if (event.control != SLATE_CONTROL_PUSH && dismiss_editor_choice(event, synthesis, config, action)) return action;
    if (perf_held_ && (event.control == SLATE_CONTROL_SOUND || event.control == SLATE_CONTROL_ENV))
        return jump_perf_shortcut(event, synthesis);
    switch (event.control) {
    case SLATE_CONTROL_SEQ:
    case SLATE_CONTROL_PERF:
    case SLATE_CONTROL_SOUND:
    case SLATE_CONTROL_ENV:
    case SLATE_CONTROL_MOD:
        return press_section(event, synthesis, config);
    case SLATE_CONTROL_TIMBRE:
        return press_timbre(event, synthesis, config);
    case SLATE_CONTROL_MENU:
        press_menu(synthesis, config);
        return PanelAction::redraw;
    case SLATE_CONTROL_PUSH:
        return press_push(event, synthesis, edit, config);
    default:
        return PanelAction::none;
    }
}

bool slate::SoundPanel::accept_button_edge(const slate_panel_event& event) {
    bool perf_tap = false;
    if (event.control == SLATE_CONTROL_PERF) {
        if (event.value == SLATE_PANEL_PRESSED) {
            last_turn_ = {};
            perf_held_ = true;
            perf_modified_ = false;
            return false;
        }
        perf_tap = event.value == SLATE_PANEL_RELEASED && perf_held_ && !perf_modified_;
        perf_held_ = false;
        perf_modified_ = false;
    }
    if (event.value != SLATE_PANEL_PRESSED && !perf_tap) return false;
    if (perf_held_ && event.control != SLATE_CONTROL_PERF) perf_modified_ = true;
    return true;
}

bool slate::SoundPanel::dismiss_performance_draft(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                                  PanelConfig config, PanelAction& action) {
    if (!show_performance()) return false;
    const auto pages = sequence_page_filter(synthesis.sequencer());
    const auto page = performance_page(pages);
    const auto kind = library_page_kind(page);
    uint8_t resident_slot{};
    (void)library_resident(kind, synthesis, resident_slot);
    if (preset::pattern_kind(kind) && library_awaits_confirmation(config, kind, resident_slot) &&
        event.control != SLATE_CONTROL_PUSH && event.control != SLATE_CONTROL_PERF) {
        release_pattern_library(config, kind, event.capture_us, true);
        rejected_ = false;
        if (event.control == SLATE_CONTROL_MENU) {
            action = PanelAction::redraw;
            return true;
        }
    }
    if (event.control != SLATE_CONTROL_MENU || !pages.acid || page == SLATE_PARAMETER_PAGE_SEQ_TRANSPORT) return false;
    const auto* resident = synthesis.acid_resident(timbre_);
    if (resident == nullptr) return false;
    if ((page == SLATE_PARAMETER_PAGE_SEQ_ACID_PITCH || page == SLATE_PARAMETER_PAGE_SEQ_ACID_MODIFIERS) &&
        resident->pitch_draft.active) {
        synthesis.discard_acid_pitch_draft(timbre_);
    } else if (page == SLATE_PARAMETER_PAGE_SEQ_ACID_TIME && resident->time_draft.active) {
        synthesis.discard_acid_time_draft(timbre_);
    } else {
        return false;
    }
    rejected_ = false;
    action = PanelAction::redraw;
    return true;
}

slate::PanelAction slate::SoundPanel::press_program_name(const slate_panel_event& event, PanelConfig config) {
    if (event.control == SLATE_CONTROL_MENU) {
        refresh_preset(config.operation);
    } else if (event.control == SLATE_CONTROL_PUSH &&
               config.operation != nullptr && config.operation->save_name().text[0] > ' ') {
        view_ = View::preset;
        preset_submitted_ = true;
        preset_request_ = PresetRequest::submit;
    } else return PanelAction::none;
    return PanelAction::redraw;
}

bool slate::SoundPanel::dismiss_editor_choice(const slate_panel_event& event, const SynthesisRuntime& synthesis,
                                              PanelConfig config, PanelAction& action) {
    const bool menu = event.control == SLATE_CONTROL_MENU;
    const bool cancel_engine = menu && engine_choice_ != no_engine_choice && !engine_choice_submitted_;
    const bool cancel_bank = menu && bank_choice_.active;
    const bool cancel_load = menu && view_ == View::editor && config.banks.loading &&
        config.banks.from_panel && config.cancel_banks != nullptr;
    if (cancel_load) config.cancel_banks(config.context);
    bank_choice_ = {};
    bank_busy_ = bank_failed_ = false;
    engine_choice_ = no_engine_choice;
    engine_choice_submitted_ = false;
    action = PanelAction::redraw;
    if (cancel_engine || cancel_bank || cancel_load) {
        rejected_ = false;
        return true;
    }
    const bool draft_dirty = config.operation != nullptr && config.operation->phrase_draft_dirty();
    if (menu && (draft_dirty || discard_owner_ != SequencerRuntime::no_capture_owner)) {
        if (config.operation != nullptr) config.operation->clear_phrase_draft_dirty();
        discard_owner_ = SequencerRuntime::no_capture_owner;
        rejected_ = false;
        return true;
    }
    discard_owner_ = SequencerRuntime::no_capture_owner;
    if (draft_dirty) {
        rejected_ = true;
        return true;
    }
    if (show_performance() && menu) {
        const auto page = performance_page(sequence_page_filter(synthesis.sequencer()));
        if (library_page(page)) {
            auto& library = pattern_library(library_page_kind(page));
            library.confirmation = {};
            library.status = FatStatus::ready;
        }
    }
    return false;
}

slate::PanelAction slate::SoundPanel::jump_perf_shortcut(const slate_panel_event& event,
                                                         const SynthesisRuntime& synthesis) {
    const auto* snapshot = edited_controls(synthesis, timbre_);
    if (snapshot == nullptr) return PanelAction::none;
    const uint8_t engine_mask = snapshot->modulation.layout->engine_mask;
    const uint16_t target = event.control == SLATE_CONTROL_ENV ? SLATE_PARAMETER_PAGE_ENV_FILTER_AD :
        SLATE_PARAMETER_PAGE_SOUND_SYNTH_FILTER;
    if (!page_applies(slate_parameter_pages[target], slate_parameter_pages[target].section, engine_mask))
        return PanelAction::none;
    open_editor_page(target, editor_page(engine_mask, sequence_page_filter(synthesis.sequencer())));
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::press_section(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                                    PanelConfig config) {
    if (in_setup() && config.config_dirty && !setup_exit_prompt_) {
        return_to_setup(config);
        setup_exit_prompt_ = true;
        return PanelAction::redraw;
    }
    setup_exit_prompt_ = false;
    const auto* snapshot = edited_controls(synthesis, timbre_);
    if (snapshot == nullptr) return PanelAction::none;
    const auto section = event.control == SLATE_CONTROL_SEQ ? SLATE_PARAMETER_SECTION_SEQ :
        event.control == SLATE_CONTROL_PERF ? SLATE_PARAMETER_SECTION_PERF :
        event.control == SLATE_CONTROL_SOUND ? SLATE_PARAMETER_SECTION_SOUND :
        event.control == SLATE_CONTROL_ENV ? SLATE_PARAMETER_SECTION_ENV : SLATE_PARAMETER_SECTION_MOD;
    const auto sequence_pages = sequence_page_filter(synthesis.sequencer());
    const auto previous_page = editor_page(snapshot->modulation.layout->engine_mask, sequence_pages);
    select_page(section, snapshot->modulation.layout->engine_mask, sequence_pages);
    const auto selected_page = editor_page(snapshot->modulation.layout->engine_mask, sequence_pages);
    if (previous_page != selected_page && library_page(previous_page))
        release_pattern_library(config, library_page_kind(previous_page), event.capture_us);
    const auto library_kind = library_page_kind(selected_page);
    if (section == SLATE_PARAMETER_SECTION_SEQ && preset::pattern_kind(library_kind) &&
        previous_page != selected_page) {
        uint8_t resident_slot{};
        (void)library_resident(library_kind, synthesis, resident_slot);
        const auto& library = pattern_library(library_kind);
        (void)preview_pattern(config, event.capture_us, library_kind, resident_slot, {library.bank, library.slot});
    }
    return PanelAction::redraw;
}

slate::PanelAction slate::SoundPanel::press_timbre(const slate_panel_event& event, const SynthesisRuntime& synthesis,
                                                   PanelConfig config) {
    if (view_ != View::editor && view_ != View::loop &&
        (view_ != View::preset || preset_kind_ != preset::Kind::program || preset_submitted_) &&
        (view_ != View::midi || midi_page_ != SLATE_PARAMETER_PAGE_MIDI_RECEIVE))
        return PanelAction::none;
    for (uint8_t index = 0; index < library_kind_count; ++index)
        cancel_pattern_confirmation(config, static_cast<preset::Kind>(preset::pattern_kinds[index].kind),
                                    event.capture_us);
    for (uint8_t owner = 0; owner < direct_midi_timbre_count; ++owner)
        for (uint8_t index = 0; index < library_kind_count; ++index) {
            auto& library = pattern_libraries_[index][owner];
            library.confirmation = {};
            library.status = FatStatus::ready;
        }
    timbre_ = (timbre_ + 1) % timbre_count;
    view_page_ = no_view_page;
    if (view_ == View::preset) {
        if (auditioning(config.operation)) config.operation->next_audition_session();
        if (morph_b_browser_) {
            morph_browser_engine_ = synthesis.bound_engine(timbre_);
            if (filter_.engine != EngineId::unbound) filter_.engine = morph_browser_engine_;
        }
        selection_ = morph_b_browser_ ?
            (config.morph != nullptr && config.morph->b_address(timbre_).linked() ?
             config.morph->b_address(timbre_) : b_browser_selection_[timbre_]) :
            config.programs[timbre_];
        refresh_preset(config.operation);
    }
    rejected_ = false;
    return PanelAction::redraw;
}

void slate::SoundPanel::press_menu(const SynthesisRuntime& synthesis, PanelConfig config) {
    rejected_ = false;
    if (view_ == View::editor) {
        const auto* snapshot = edited_controls(synthesis, timbre_);
        if (back_editor_page(snapshot ? snapshot->modulation.layout->engine_mask : 0,
                             sequence_page_filter(synthesis.sequencer()))) return;
        tool_ = Tool::panic;
        silenced_ = false;
        view_ = View::tools;
    } else if (view_ == View::preset && morph_b_browser_) {
        ++preset_session_;
        preset_submitted_ = false;
        preset_request_ = PresetRequest::none;
        morph_b_browser_ = false;
        view_ = View::editor;
    } else if (view_ == View::preset && preset_status_ == FatStatus::confirmation) {
        ++preset_session_;
        if (config.operation != nullptr) config.operation->clear_save_name();
        preset_status_ = slot_status_;
    } else if (view_ == View::midi && midi_page_ > SLATE_PARAMETER_PAGE_MIDI_PORTS) {
        --midi_page_;
    } else if (view_ == View::setup) {
        setup_exit_prompt_ = config.config_dirty && !setup_exit_prompt_;
        if (!setup_exit_prompt_) {
            tool_ = Tool::setup;
            view_ = View::tools;
        }
    } else if (in_setup()) {
        return_to_setup(config);
    } else if (view_ != View::tools) {
        if (view_ == View::preset && config.operation) config.operation->clear_save_name();
        view_ = View::tools;
    }
    else view_ = View::editor;
}

slate::PanelAction slate::SoundPanel::press_push(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                                 PanelEditObserver edit, PanelConfig config) {
    if (show_performance()) {
        const auto pages = sequence_page_filter(synthesis.sequencer());
        const auto page = performance_page(pages);
        if (library_page(page)) {
            const auto kind = library_page_kind(page);
            uint8_t resident_slot{};
            return library_resident(kind, synthesis, resident_slot) ?
                push_pattern_library(config, kind, resident_slot, event.capture_us) : PanelAction::none;
        }
        if (acid_owned_page(pages, page)) return push_acid_performance(synthesis, edit);
        return push_performance(synthesis, edit, config);
    }
    if (view_ == View::editor) return push_editor(synthesis, edit, config);
    if (view_ == View::status) return PanelAction::reset_audio_load_peak;
    if (view_ == View::confirm_maintenance) return PanelAction::maintenance;
    if (view_ == View::usb_audio) {
        return !config.usb_audio.reconnecting && !config.usb_audio.failed &&
            usb_audio_choice_ != config.usb_audio.enabled ? PanelAction::usb_audio_apply : PanelAction::none;
    }
    if (view_ == View::preset) {
        if (preset_submitted_ || config.write_busy) return PanelAction::none;
        if (preset_kind_ == preset::Kind::program && naming_bank(config.operation)) {
            if (!bank_name_known_ ||
                (preset_status_ != FatStatus::pending && preset_status_ != FatStatus::saved)) return PanelAction::none;
            edit_program_name(*config.operation, bank_name_);
            return PanelAction::redraw;
        }
        const auto mode = config.operation != nullptr ? config.operation->preset_mode() : PresetMode::load;
        if (no_matches_ || (filter_.active() && mode != PresetMode::save &&
                            slot_status_ == FatStatus::pending)) return PanelAction::none;
        if (slot_status_ == FatStatus::pending && !(mode == PresetMode::load && edit.notify))
            return PanelAction::none;
        if (auditioning(config.operation) && slot_status_ != FatStatus::located) {
            refresh_preset(config.operation);
            return PanelAction::redraw;
        }
        preset_submitted_ = true;
        preset_request_ = preset_status_ == FatStatus::confirmation ?
            PresetRequest::confirmed : PresetRequest::submit;
        return PanelAction::redraw;
    }
    if (view_ == View::setup) {
        if (setup_exit_prompt_) {
            setup_exit_prompt_ = false;
            open_config(config, true);
        } else open_setup_section(config);
        return PanelAction::redraw;
    }
    if (view_ == View::midi) {
        ++midi_page_;
        if (midi_page_ >= SLATE_PARAMETER_PAGE_COUNT ||
            slate_parameter_pages[midi_page_].section != SLATE_PARAMETER_SECTION_MIDI)
            midi_page_ = SLATE_PARAMETER_PAGE_MIDI_RECEIVE;
        rejected_ = false;
        return PanelAction::redraw;
    }
    if (view_ == View::loop) {
        slate_parameter_value start{};
        rejected_ = !synthesis.transport().read_setting(SLATE_PARAMETER_TRANSPORT_START_LOOP, start) ||
                    !synthesis.set_transport_setting(SLATE_PARAMETER_TRANSPORT_LOOP, start, 0);
        return PanelAction::redraw;
    }
    if (view_ != View::tools) return PanelAction::none;
    if (tool_ == Tool::panic) {
        silenced_ = true;
        return PanelAction::panic;
    }
    if (tool_ == Tool::setup) {
        view_ = View::setup;
        setup_exit_prompt_ = false;
        rejected_ = false;
    } else if (tool_ == Tool::loop) {
        view_ = View::loop;
        rejected_ = false;
    } else if (tool_ == Tool::program) {
        open_preset(config, preset::Kind::program, config.programs[timbre_]);
    } else if (tool_ == Tool::projects) {
        open_preset(config, preset::Kind::project, {0, project_choice_});
    } else view_ = tool_ == Tool::recovery ? View::confirm_maintenance : View::status;
    return PanelAction::redraw;
}

void slate::SoundPanel::return_to_setup(PanelConfig config) {
    if (view_ == View::preset && config.operation != nullptr) config.operation->clear_save_name();
    view_ = View::setup;
}

void slate::SoundPanel::open_setup_section(PanelConfig config) {
    rejected_ = false;
    switch (setup_section_) {
    case SetupSection::usb_audio:
        usb_audio_choice_ = config.usb_audio.enabled;
        view_ = View::usb_audio;
        return;
    case SetupSection::midi:
        view_ = View::midi;
        midi_page_ = SLATE_PARAMETER_PAGE_MIDI_RECEIVE;
        return;
    case SetupSection::general:
    default:
        open_config(config, setup_section_ == SetupSection::save);
        return;
    }
}

void slate::SoundPanel::open_preset(PanelConfig config, preset::Kind kind, preset::CatalogAddress selection) {
    preset_kind_ = kind;
    morph_b_browser_ = false;
    filter_ = {};
    if (config.operation != nullptr)
        config.operation->set_preset_mode(kind == preset::Kind::config ? PresetMode::save : PresetMode::load);
    selection_ = selection;
    view_ = View::preset;
    bank_turned_ = kind == preset::Kind::program;
    refresh_preset(config.operation);
}

void slate::SoundPanel::open_config(PanelConfig config, bool submit) {
    open_preset(config, preset::Kind::config, {0, preset::config_slot});
    if (!submit || config.write_busy) return;
    preset_submitted_ = true;
    preset_request_ = PresetRequest::submit;
}

slate::PanelAction slate::SoundPanel::push_editor(SynthesisRuntime& synthesis, PanelEditObserver edit,
                                                  PanelConfig config) {
    if (bank_choice_.active) {
        const auto* snapshot = edited_controls(synthesis, timbre_);
        const auto generation = synthesis.sound_incarnation(timbre_);
        const auto slot = snapshot == nullptr ? slate::no_engine_bank :
            slate::engine_bank_slot(snapshot->modulation.engine_id, bank_choice_.parameter);
        const bool current = slot != slate::no_engine_bank && bank_choice_.binding_generation == generation &&
            bank_choice_.original == engine_bank(*snapshot, static_cast<uint8_t>(slot)).number;
        slate_parameter_value value{};
        value.discrete = bank_choice_.highlighted;
        if (current) {
            edit();
            apply_sound_edit(synthesis, config, bank_choice_.parameter, value);
        } else {
            bank_busy_ = false;
            rejected_ = true;
        }
        if (!bank_busy_) bank_choice_ = {};
        return PanelAction::redraw;
    }
    if (engine_choice_ != no_engine_choice && !engine_choice_submitted_) {
        slate_parameter_value choice{};
        choice.discrete = engine_choice_;
        if (engine_choice_generation_ == synthesis.sound_incarnation(timbre_)) {
            edit();
            apply_sound_edit(synthesis, config, SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE, choice);
            rejected_ = rejected_ || bank_busy_;
            bank_busy_ = false;
        } else rejected_ = true;
        engine_choice_submitted_ = !rejected_;
        if (!engine_choice_submitted_) engine_choice_ = no_engine_choice;
        return PanelAction::redraw;
    }
    const auto* snapshot = edited_controls(synthesis, timbre_);
    if (snapshot == nullptr) return PanelAction::none;
    const uint8_t engine_mask = snapshot->modulation.layout->engine_mask;
    const auto view = editor_page(engine_mask);
    if (view == SLATE_PARAMETER_PAGE_PERF_MORPH) {
        if (!morph_clear_armed_ || config.morph == nullptr) return PanelAction::none;
        morph_clear_armed_ = false;
        config.morph->clear_b(timbre_);
        edit();
        return PanelAction::redraw;
    }
    if (editor_page_kind(view) == EditorPageKind::random) return press_random(synthesis, edit, config);
    if (snapshot->modulation.engine_id == EngineId::kick &&
        editor_page(SLATE_PARAMETER_ENGINE_KICK) == SLATE_PARAMETER_PAGE_PERF_KICK_MIX) {
        synthesis.cycle_solo_layer(timbre_);
        return PanelAction::redraw;
    }
    const auto* binding = slate_parameter_page_gesture_binding(view, engine_mask, first_parameter_slot,
                                                               SLATE_PARAMETER_ANY_PROVIDER,
                                                               SLATE_PARAMETER_GESTURE_PUSH);
    slate_parameter_value current_storage{};
    const auto* current = binding == nullptr ? nullptr :
        authored_value(*snapshot, config, binding->parameter_index, current_storage);
    if (binding != nullptr && current != nullptr) {
        slate_parameter_value value = *current;
        value.discrete = value.discrete == 0 ? 1 : 0;
        const auto status = apply_timbre_edit(synthesis, config, binding->parameter_index, value);
        if (status == ControlStageStatus::staged) edit();
        rejected_ = status != ControlStageStatus::staged && status != ControlStageStatus::unchanged;
        return PanelAction::redraw;
    }
    if (binding != nullptr) {
        rejected_ = true;
        return PanelAction::redraw;
    }
    const auto& page = slate_parameter_pages[view];
    if (page.family < SLATE_PARAMETER_FAMILY_COUNT) {
        auto& cursor = family_cursor_[timbre_][page.family];
        cursor = static_cast<uint8_t>((cursor + 1u) % page.family_members);
        rejected_ = false;
        return PanelAction::redraw;
    }
    if (view == SLATE_PARAMETER_PAGE_SOUND_FM_ROUTES) {
        const auto* algorithm = selected_fm_algorithm(display_controls(*snapshot, config));
        const uint8_t parts = algorithm == nullptr ? 0u : fm_route_part_count(*algorithm);
        rejected_ = parts <= 1u;
        if (!rejected_)
            fm_route_part_[timbre_] = static_cast<uint8_t>((fm_route_part_[timbre_] % parts + 1u) % parts);
        return PanelAction::redraw;
    }
    if (view == SLATE_PARAMETER_PAGE_SOUND_FM_ALGO || has_graph(view)) {
        view_page_ = view_page_ == view ? no_view_page : view;
        graph_encoder_ = no_graph_encoder;
        rejected_ = false;
        return PanelAction::redraw;
    }
    return PanelAction::none;
}

void slate::SoundPanel::keep_program(PresetOperation& operation) {
    operation.set_preset_mode(PresetMode::load);
    begin_preset_request();
    report_preset(FatStatus::loaded, nullptr, &operation);
}

void slate::SoundPanel::edit_program_name(PresetOperation& operation, const preset::ProgramName& working_name) {
    operation.begin_program_edit(timbre_, working_name);
    ++preset_session_;
    preset_status_ = slot_status_;
    name_cursor_ = 0;
    view_ = View::program_name;
    begin_preset_request();
}

void slate::SoundPanel::advance_filtered_slot() {
    auto& slot = selection_.slot;
    if (scan_direction_ < 0) slot = slot == 1 ? preset::slot_max : slot - 1;
    else slot = slot == preset::slot_max ? 1 : slot + 1;
    if (morph_b_browser_) b_browser_selection_[timbre_] = selection_;
}

void slate::SoundPanel::report_bank_name(const preset::ProgramName* name) {
    bank_name_ = name ? *name : preset::ProgramName{""};
    bank_name_known_ = true;
}

void slate::SoundPanel::refresh_preset(PresetOperation* operation) {
    for (auto& entry : slot_index_) entry = {};
    report_bank_name(nullptr);
    bank_name_known_ = false;
    preview_selection(operation);
}

void slate::SoundPanel::preview_selection(PresetOperation* operation) {
    no_matches_ = false;
    if (view_ == View::program_name) view_ = View::preset;
    ++preset_session_;
    if (operation != nullptr) operation->clear_save_name();
    preset_submitted_ = false;
    const bool browse = preset_kind_ != preset::Kind::config;
    preset_request_ = browse ? PresetRequest::preview : PresetRequest::none;
    preset_status_ = slot_status_ = browse ? FatStatus::pending : FatStatus::ready;
    program_engine_ = EngineId::unbound;
    if (preset_kind_ != preset::Kind::program || !filter_.active() ||
        !operation || !filtering_mode(*operation)) return;
    // Skip known misses in RAM. Re-read a match before offering it or playing it.
    for (uint16_t visited = 0; visited < preset::slot_max; ++visited) {
        const auto& entry = slot_index_[selection_.slot - 1];
        if (entry.unknown() || (entry.engine != EngineId::unbound &&
                                filter_.matches(entry.category, entry.engine))) return;
        advance_filtered_slot();
    }
    no_matches_ = true;
    preset_request_ = PresetRequest::none;
    preset_status_ = slot_status_ = FatStatus::missing;
}

void slate::SoundPanel::report_preset(FatStatus status, const preset::Candidate* candidate,
                                      PresetOperation* operation) {
    if ((status == FatStatus::saved || status == FatStatus::loaded) && preset_kind_ == preset::Kind::project)
        project_choice_ = selection_.slot;
    if (preset_kind_ == preset::Kind::program && selection_.slot && selection_.slot <= preset::slot_max) {
        auto& entry = slot_index_[selection_.slot - 1];
        const bool vacant = status == FatStatus::missing || status == FatStatus::damaged ||
                            status == FatStatus::version;
        if (candidate) entry = {candidate->sounds[0].engine, candidate->name.category};
        else if (vacant) entry = {EngineId::unbound, 0};
        if (filter_.active() && !preset_submitted_ && operation && filtering_mode(*operation) &&
            (vacant || (status == FatStatus::located && candidate && !filter_.matches(*candidate)))) {
            preview_selection(operation);
            return;
        }
    }
    if (candidate && preset_kind_ == preset::Kind::program) {
        program_name_ = candidate->name;
        program_engine_ = candidate->sounds[0].engine;
    }
    if (status != FatStatus::confirmation && status != FatStatus::busy &&
        (status != FatStatus::pending || !preset_submitted_)) slot_status_ = status;
    if (status == FatStatus::saved && operation != nullptr) operation->clear_save_name();
    if (status != FatStatus::pending) preset_submitted_ = false;
    preset_status_ = status;
    if (morph_b_browser_ && status == FatStatus::loaded) {
        morph_b_browser_ = false;
        view_ = View::editor;
    }
}

void slate::SoundPanel::report_program_change(FatStatus status, preset::Kind kind, uint16_t slot, uint8_t mask,
                                             uint8_t bank) {
    if (program_change_.confirming && status == FatStatus::busy) {
        program_change_.busy = true;
        return;
    }
    if (status == FatStatus::confirmation) perf_held_ = false;
    program_change_ = {kind, slot, mask, bank, status, status == FatStatus::confirmation, false};
}

bool slate::SoundPanel::clear_program_result() {
    const bool changed = program_change_.status != FatStatus::ready;
    program_change_ = {};
    return changed;
}

void slate::SoundPanel::render_program_change(ApplicationStatus& display, const SynthesisRuntime& synthesis) const {
    const auto& pc = program_change_;
    if (pc.status == FatStatus::ready) return;
    if (pc.confirming) {
        for (char& cell : display.cells) cell = ' ';
        const bool importing = pc.slot == 0;
        write_display_row(display.cells, heading_row, importing ? "MIDI IMPORT" : recall_kind_label(pc.kind));
        if (!importing && preset::banked_kind(pc.kind)) {
            char address[] = "Bank 000  Slot 000";
            write_library_address(address, pc.bank, pc.slot);
            write_display_row(display.cells, selection_row, address);
        }
        const char* target = pc.mask == timbre_bit(0) ? "A" : pc.mask == timbre_bit(1) ? "B" : "A+B";
        write_display_row(display.cells, feedback_row, target);
        if (pc.busy) write_display_row(display.cells, feedback_row, "BUSY", sizeof("A+B  ") - 1);
        write_display_row(display.cells, help_row, "PUSH discard edits");
        return;
    }
    const auto row = view_ == View::preset && preset_status_ == FatStatus::confirmation ? feedback_row : help_row;
    for (uint32_t column = 0; column < SLATE_DISPLAY_COLUMNS; ++column)
        display.cells[row * SLATE_DISPLAY_COLUMNS + column] = ' ';
    const bool pattern = preset::pattern_kind(pc.kind);
    if (pattern) {
        for (uint32_t column = 0; column < SLATE_DISPLAY_COLUMNS; ++column)
            display.cells[feedback_row * SLATE_DISPLAY_COLUMNS + column] = ' ';
    }
    if (pattern) {
        write_display_row(display.cells, heading_row, recall_kind_label(pc.kind));
        char bank_label[] = "BANK 000";
        write_bank_number(pc.bank, bank_label + sizeof("BANK ") - 1);
        write_display_row(display.cells, selection_row, bank_label);
    } else write_display_row(display.cells, row, "MIDI");
    write_display_row(display.cells, row,
                      pc.status == FatStatus::stale ? "CANCELLED" :
                      pc.status == FatStatus::missing ? "EMPTY SLOT" : storage_label(pc.status),
                      pattern ? 0 : sizeof("MIDI ") - 1);
    if (pattern && pc.status == FatStatus::loaded) {
        const auto transport_state = synthesis.transport().state();
        if (transport_state == TransportState::stopped)
            write_display_row(display.cells, feedback_row, "START TRANSPORT");
        else if (transport_state == TransportState::waiting || transport_state == TransportState::lost)
            write_display_row(display.cells, feedback_row, "WAIT FOR CLOCK");
        else {
            bool matching_mode = false;
            bool note_trigger = false;
            const auto& sequencer = synthesis.sequencer();
            for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
                if ((pc.mask & timbre_bit(timbre)) == 0) continue;
                const bool matches = synthesis.pattern_mode_matches(timbre, pc.kind);
                matching_mode |= matches;
                slate_parameter_value trigger{};
                if (matches && pc.kind == preset::Kind::linear_pattern &&
                    sequencer.read_setting(timbre, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger) &&
                    trigger.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE)
                    note_trigger = true;
            }
            if (!matching_mode) write_display_row(display.cells, feedback_row, "CHECK SEQ MODE");
            else if (note_trigger) write_display_row(display.cells, feedback_row, "LINEAR: NOTE TRIG");
            else write_display_row(display.cells, feedback_row, "PATTERN SELECTED");
        }
    }
}

void slate::SoundPanel::render_banks(ApplicationStatus& display, const SynthesisRuntime& synthesis,
                                     PanelConfig config) const {
    const auto& snapshot = *edited_controls(synthesis, timbre_);
    const auto& active = *synthesis.active_controls(timbre_);
    const auto& status = config.banks;
    const auto& fields = slate::engine_bank_fields(snapshot.modulation.engine_id);
    bool busy = bank_busy_ || editor_busy(synthesis, config);
    const ShownBank* highlighted = nullptr;
    render_heading(display.cells, SLATE_PARAMETER_PAGE_SOUND_WT_BANK, snapshot.modulation.layout->engine_mask, rejected_);
    for (uint8_t slot = 0; slot < fields.count; ++slot) {
        const auto accepted = engine_bank(snapshot, slot);
        const bool highlight = bank_choice_.active && bank_choice_.parameter == fields.parameters[slot] &&
            bank_choice_.original == accepted.number &&
            bank_choice_.binding_generation == synthesis.sound_incarnation(timbre_);
        const auto number = highlight ? bank_choice_.highlighted : accepted.number;
        const auto* shown = status.shown == nullptr || !status.shown[slot].known ||
            status.shown[slot].epoch != status.media_epoch || status.shown[slot].info.number != number
            ? nullptr : &status.shown[slot];
        if (highlight) highlighted = shown;
        char line[SLATE_DISPLAY_COLUMNS + 1];
        for (char& cell : line) cell = ' ';
        line[SLATE_DISPLAY_COLUMNS] = '\0';
        const bool stale = !highlight && (status.stale_lanes & bank_slot_mask(slot)) != 0;
        if (highlight || stale) line[0] = highlight ? '>' : '*';
        line[wavetable_bank_line_lane_column] = static_cast<char>('1' + slot);
        line[wavetable_bank_line_prefix_column] = preset::wave_file_prefix;
        slate::write_decimal_digits(line + wavetable_bank_line_prefix_column + 1u, preset::wave_file_digits, number);
        for (uint8_t index = 0; !stale && shown != nullptr && index < wavetable_bank_line_name_bytes &&
                                shown->info.name[index] != '\0'; ++index)
            line[wavetable_bank_line_name_column + index] = shown->info.name[index];
        // The resident kind wins: the file behind the number may have changed since it was loaded.
        const auto kind = highlight ? shown == nullptr ? uint8_t{0} : shown->info.kind : accepted.kind;
        if (kind != 0) line[wavetable_bank_line_kind_column] = kind == wavetable_format::morph_kind ? 'M' : 'S';
        write_display_row(display.cells, selection_row + slot, line);
        busy = busy || accepted.number != engine_bank(active, slot).number;
    }
    if (busy) return write_display_row(display.cells, help_row, "BUSY");
    if (!bank_choice_.active) {
        if (bank_failed_ && status.timbre == timbre_ && status.result != FatStatus::loaded &&
            status.result != FatStatus::ready)
            write_display_row(display.cells, help_row, storage_label(status.result));
        else if (status.stale_lanes) write_display_row(display.cells, help_row, "* RAM ONLY  RESELECT");
        return;
    }
    if (highlighted != nullptr && highlighted->status != FatStatus::ready)
        return write_display_row(display.cells, help_row, storage_label(highlighted->status));
    const bool single = highlighted != nullptr && highlighted->info.kind == wavetable_format::single_kind;
    char help[] = "SINGLE 00 PUSH APPLY";
    if (single) slate::write_decimal_digits(help + sizeof("SINGLE ") - 1u, sizeof("00") - 1u, highlighted->info.frames);
    write_display_row(display.cells, help_row, single ? help :
                      highlighted != nullptr ? "MORPH     PUSH APPLY" : "PUSH APPLY MENU BACK");
}

void slate::SoundPanel::cancel_menu(PresetOperation* operation) {
    perf_held_ = false;
    perf_modified_ = false;
    last_turn_ = {};
    discard_owner_ = SequencerRuntime::no_capture_owner;
    if (operation != nullptr) operation->clear_phrase_draft_dirty();
    engine_choice_ = no_engine_choice;
    engine_choice_submitted_ = false;
    bank_choice_ = {};
    bank_busy_ = bank_failed_ = false;
    rejected_ = false;
    setup_exit_prompt_ = false;
    if (view_ == View::tools || view_ == View::confirm_maintenance || view_ == View::midi ||
        view_ == View::usb_audio || view_ == View::setup || browsing_presets()) view_ = View::editor;
}

uint64_t slate::SoundPanel::control_generation(const SynthesisRuntime& synthesis) const {
    if (browsing_presets() && preset_kind_ == preset::Kind::program)
        return synthesis.sound_incarnation(timbre_);
    if (view_ != View::editor || show_performance()) return 0;
    const auto* snapshot = edited_controls(synthesis, timbre_);
    if (snapshot == nullptr) return 0;
    const auto page = editor_page(snapshot->modulation.layout->engine_mask);
    if (synthesis.binding_transition_pending(timbre_)) return 0;
    if (page == SLATE_PARAMETER_PAGE_PERF_OUTPUT)
        return (snapshot->generation << 1u) | static_cast<uint64_t>(synthesis.timbre_muted(timbre_));
    if (page == SLATE_PARAMETER_PAGE_SOUND_WT_BANK)
        return synthesis.sound_revision(timbre_);
    return snapshot->generation;
}

void slate::SoundPanel::render_acid_performance(ApplicationStatus& display, const SynthesisRuntime& synthesis,
                                                uint16_t page) const {
    const auto* resident = synthesis.acid_resident(timbre_);
    const bool have_editor = acid_editor(resident);
    const auto* snapshot = edited_controls(synthesis, timbre_);
    const uint8_t engine_mask = snapshot == nullptr ? SLATE_PARAMETER_ENGINE_ACID :
        snapshot->modulation.layout->engine_mask;
    const auto field = [&](uint8_t encoder, const char* label, const char* text) {
        render_encoder_text(display.cells, encoder, label, text);
    };
    const auto timing_group = [&]() {
        if (!have_editor) return acid_positions_per_view;
        const auto& edited = resident->payloads[resident->editor.slot];
        return acid_bar_positions(edited.meter, edited.grid);
    };
    const auto cursor_help = [&](uint8_t position, uint8_t capacity, char prefix) {
        const bool draft = (page == SLATE_PARAMETER_PAGE_SEQ_ACID_PITCH ||
                            page == SLATE_PARAMETER_PAGE_SEQ_ACID_MODIFIERS) ?
            resident->pitch_draft.active :
            page == SLATE_PARAMETER_PAGE_SEQ_ACID_TIME && resident->time_draft.active;
        if (draft) {
            write_display_row(display.cells, help_row, "DRAFT BACK=CANCEL");
            return;
        }
        StatusLine line{};
        char view[sizeof("8")]{};
        char cell[sizeof("16")]{};
        char position_text[sizeof("V8/P16")]{};
        constexpr size_t view_separator_offset = 2;
        constexpr size_t position_prefix_offset = 3;
        constexpr size_t position_tens_offset = 4;
        constexpr size_t position_ones_offset = 5;
        const auto view_length = write_decimal_text(static_cast<uint32_t>(position / capacity) + 1u, view);
        const auto cell_length = write_decimal_text(static_cast<uint32_t>(position % capacity) + 1u, cell);
        position_text[0] = prefix;
        std::memcpy(position_text + 1, view, view_length);
        position_text[view_separator_offset] = '/';
        position_text[position_prefix_offset] = 'P';
        if (cell_length == 1) {
            position_text[position_tens_offset] = '0';
            position_text[position_ones_offset] = cell[0];
        } else std::memcpy(position_text + position_tens_offset, cell, cell_length);
        (void)line.append(position_text);
        write_display_row(display.cells, help_row, line.text);
    };

    render_heading(display.cells, page, 0, rejected_, sequence_page_filter(synthesis.sequencer()));
    if (page == SLATE_PARAMETER_PAGE_SEQ_ACID_PLAY) {
        char value[sizeof("4294967295")]{};
        if (resident->playing.valid) {
            const bool library = resident->playing.slot >= acid_working_pattern_slot_count;
            const auto slot_length = library ? sizeof("LB") - 1 :
                write_decimal_text(static_cast<uint32_t>(resident->playing.slot) + 1u, value);
            if (library) std::memcpy(value, "LB", slot_length);
            char playing_position[sizeof("16:64")]{};
            constexpr size_t playhead_ones_offset = 2;
            const auto slot_offset = slot_length == 1 ? 1u : 0u;
            if (slot_offset != 0) playing_position[0] = '0';
            std::memcpy(playing_position + slot_offset, value, slot_length);
            const auto separator = slot_offset + slot_length;
            playing_position[separator] = ':';
            const auto playhead = synthesis.sequencer().acid_playhead(timbre_);
            if (playhead == UINT8_MAX) std::memcpy(playing_position + separator + 1u, "--", sizeof("--"));
            else {
                const auto position_length = write_decimal_text(static_cast<uint32_t>(playhead) + 1u, value);
                if (position_length == 1) {
                    playing_position[separator + 1u] = '0';
                    playing_position[separator + playhead_ones_offset] = value[0];
                } else std::memcpy(playing_position + separator + 1u, value, position_length);
            }
            field(first_encoder, "PLAY", playing_position);
        } else field(first_encoder, "PLAY", unavailable_value);
        const auto* root = field_binding(page, engine_mask, second_encoder);
        if (root != nullptr) {
            slate_parameter_value root_value{};
            render_field(display.cells, encoder_columns, *root,
                         performance_value(synthesis, root->parameter_index, root_value) ? &root_value : nullptr,
                         true, numeric_display_cache_[second_encoder]);
        }
        const auto& rhythm = resident->playing.valid ? resident->active_pattern() :
            have_editor ? resident->payloads[resident->editor.slot] : resident->active_pattern();
        char length[sizeof("64")]{};
        const auto length_size = write_decimal_text(rhythm.length, length);
        char rhythm_value[sizeof("64/4S")]{};
        constexpr size_t grid_suffix_offset = 2;
        std::memcpy(rhythm_value, length, length_size);
        rhythm_value[length_size] = '/';
        rhythm_value[length_size + 1u] = rhythm.meter == SLATE_PARAMETER_ACID_METER_THREE_FOUR ? '3' : '4';
        rhythm_value[length_size + grid_suffix_offset] =
            rhythm.grid == SLATE_PARAMETER_ACID_GRID_TRIPLET ? 'T' : 'S';
        field(third_encoder, "L/M/G", rhythm_value);
        field(fourth_encoder, "RUN", synthesis.transport().running() ? "RUN" : "STOP");

        StatusLine line{};
        char revision[revision_hex_digits + 1]{};
        char playing[revision_status_text_bytes]{};
        if (resident->playing.valid) {
            write_revision(revision, resident->playing.revision);
            playing[0] = 'P';
            std::memcpy(playing + 1, revision, revision_hex_digits);
            (void)line.append(playing);
        } else (void)line.append("P--------");
        const auto editor_slot_length = write_decimal_text(
            have_editor ? static_cast<uint32_t>(resident->editor.slot) + 1u : 0u, value);
        char editor_slot[sizeof("E4294967295")]{};
        editor_slot[0] = 'E';
        if (have_editor) std::memcpy(editor_slot + 1, value, editor_slot_length);
        else std::memcpy(editor_slot + 1, "--", sizeof("--"));
        (void)line.append(editor_slot, true);
        const auto queued_slot_length = write_decimal_text(
            resident->queued.valid ? static_cast<uint32_t>(resident->queued.slot) + 1u : 0u, value);
        char queued_slot[sizeof("Q4294967295")]{};
        queued_slot[0] = 'Q';
        if (resident->queued.valid) std::memcpy(queued_slot + 1, value, queued_slot_length);
        else std::memcpy(queued_slot + 1, "--", sizeof("--"));
        (void)line.append(queued_slot, true);
        write_display_row(display.cells, help_row, line.text);
        return;
    }

    if (page == SLATE_PARAMETER_PAGE_SEQ_ACID_SETUP) {
        char value[sizeof("4294967295")]{};
        const auto* slot_binding = field_binding(page, engine_mask, first_encoder);
        if (slot_binding != nullptr) {
            write_decimal_text(have_editor ? static_cast<uint32_t>(resident->editor.slot) + 1u : 0u, value);
            field(first_encoder, slate_parameters[slot_binding->parameter_index].compact_label,
                  have_editor ? value : unavailable_value);
        }
        write_decimal_text(resident->queued.valid ? static_cast<uint32_t>(resident->queued.slot) + 1u : 0u, value);
        field(second_encoder, "QUEUE", resident->queued.valid ? value : unavailable_value);
        const auto pending = synthesis.acid_pending_class(timbre_);
        const char* pending_text = pending == LinearPublication::content ? "EDIT" :
            pending == LinearPublication::structural ? "STRUCT" : unavailable_value;
        field(third_encoder, "PEND", pending_text);
        static constexpr const char* const action_names[] = {"QUEUE", "REQUE", "CANC", "CLEAR"};
        field(fourth_encoder, "ACT", action_names[static_cast<uint8_t>(acid_setup_action_[timbre_])]);

        StatusLine line{};
        char revision[revision_hex_digits + 1]{};
        char detail[revision_status_text_bytes]{};
        if (have_editor) {
            write_revision(revision, resident->working_revision[resident->editor.slot]);
            detail[0] = 'E';
            std::memcpy(detail + 1, revision, revision_hex_digits);
            (void)line.append(detail);
        } else (void)line.append("E--------");
        if (resident->queued.valid) {
            write_revision(revision, resident->queued.revision);
            detail[0] = 'Q';
            std::memcpy(detail + 1, revision, revision_hex_digits);
            (void)line.append(detail, true);
        } else (void)line.append("Q--------", true);
        write_display_row(display.cells, help_row, line.text);
        return;
    }

    if (page == SLATE_PARAMETER_PAGE_SEQ_ACID_PITCH || page == SLATE_PARAMETER_PAGE_SEQ_ACID_MODIFIERS)
        cursor_help(acid_pitch_position_[timbre_], acid_positions_per_view, 'V');
    else if (page == SLATE_PARAMETER_PAGE_SEQ_ACID_TIME || page == SLATE_PARAMETER_PAGE_SEQ_ACID_RHYTHM)
        cursor_help(acid_time_position_[timbre_], timing_group(), 'B');

    for (uint8_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder) {
        const auto* binding = field_binding(page, engine_mask, encoder);
        if (binding == nullptr) continue;
        slate_parameter_value value{};
        const auto* available = performance_value(synthesis, binding->parameter_index, value) ? &value : nullptr;
        slate_parameter_value display_value{};
        if (available != nullptr && (binding->parameter_index == SLATE_PARAMETER_ACID_PITCH_INDEX ||
                                     binding->parameter_index == SLATE_PARAMETER_ACID_TIME_INDEX)) {
            display_value = *available;
            const auto zero_based = static_cast<uint32_t>(display_value.discrete - 1);
            const uint8_t group = binding->parameter_index == SLATE_PARAMETER_ACID_TIME_INDEX ?
                timing_group() : acid_positions_per_view;
            display_value.discrete = static_cast<int32_t>(zero_based % group) + 1;
            available = &display_value;
        }
        render_field(display.cells, static_cast<uint32_t>(encoder) * encoder_columns, *binding, available, true,
                     numeric_display_cache_[encoder]);
    }
}

void slate::SoundPanel::render_performance(ApplicationStatus& display, const SynthesisRuntime& synthesis,
                                           PanelConfig config) const {
    const auto pages = sequence_page_filter(synthesis.sequencer());
    const auto page = performance_page(pages);
    if (!library_page(page) && acid_owned_page(pages, page)) {
        render_acid_performance(display, synthesis, page);
        return;
    }
    render_heading(display.cells, page, 0, rejected_, pages);
    if (library_page(page)) {
        const auto kind = library_page_kind(page);
        uint8_t resident_slot{};
        const bool have_resident = library_resident(kind, synthesis, resident_slot);
        return render_pattern_library(display, config, synthesis, kind, resident_slot, have_resident);
    }
    uint32_t note_start = 0;
    uint32_t note_end = 0;
    render_performance_fields(display, synthesis, config, pages, page, note_start, note_end);

    const auto& linear = synthesis.sequencer();
    const auto owner = linear.capture_owner();
    if (discard_owner_ != SequencerRuntime::no_capture_owner && discard_owner_ == owner) {
        write_display_row(display.cells, help_row, owner == 0 ? "DROP A? PUSH/BACK" : "DROP B? PUSH/BACK");
        return;
    }
    const auto status = synthesis.transport().state();
    const char* const recording = owner == 0 ? "REC:A" : "REC:B";
    const bool lost_priority = status == TransportState::lost && page != SLATE_PARAMETER_PAGE_SEQ_TRANSPORT;
    if (lost_priority)
        for (uint8_t column = 0; column < SLATE_DISPLAY_COLUMNS; ++column)
            display.cells[help_row * SLATE_DISPLAY_COLUMNS + column] = ' ';
    const uint32_t status_column = lost_priority ? 0 : note_start == 0 ? note_end : 0;
    StatusLine line{lost_priority ? SLATE_DISPLAY_COLUMNS :
                    note_start == 0 ? SLATE_DISPLAY_COLUMNS - status_column : note_start};
    if (page == SLATE_PARAMETER_PAGE_SEQ_TRANSPORT) {
        if (status == TransportState::lost) {
            (void)line.append("CLOCK LOST - FROZEN");
        } else {
            (void)line.append(synthesis.gate_open(0) ? "A:GATE" : "A:IDLE");
            (void)line.append(synthesis.gate_open(1) ? "B:GATE" : "B:IDLE", true);
            (void)line.append(owner == SequencerRuntime::no_capture_owner ? "PUSH" : recording, true);
        }
        write_display_row(display.cells, help_row, line.text);
        return;
    }

    const bool show_recording = owner != SequencerRuntime::no_capture_owner &&
        (page != SLATE_PARAMETER_PAGE_SEQ_RECORD || owner != timbre_);
    if (show_recording) (void)line.append(recording, true);
    const auto pending_class = linear.pending_class(timbre_);
    if (pending_class == LinearPublication::content)
        (void)line.append(show_recording ? "EDIT" : "PEND EDIT", true);
    else if (pending_class == LinearPublication::structural)
        (void)line.append(show_recording ? "STRUCT" : "PEND STRUCT", true);
    if (status == TransportState::lost && page != SLATE_PARAMETER_PAGE_SEQ_MODE) (void)line.append("LOST", true);
    StatusLine detail{};
    switch (page) {
    case SLATE_PARAMETER_PAGE_SEQ_MODE:
        append_mode_detail(detail, linear, timbre_, status, pending_class);
        break;
    case SLATE_PARAMETER_PAGE_SEQ_TIME:
        (void)detail.append("LIVE");
        break;
    case SLATE_PARAMETER_PAGE_SEQ_KEY: {
        slate_parameter_value scale{};
        if (synthesis.read_performance_setting(timbre_, SLATE_PARAMETER_PITCH_SCALE, scale))
            (void)detail.append(slate_parameters[SLATE_PARAMETER_PITCH_SCALE].choices[scale.discrete].label);
        break;
    }
    case SLATE_PARAMETER_PAGE_SEQ_ROOT: {
        uint8_t key = 0;
        if (synthesis.root_override(timbre_, key)) {
            char name[encoder_columns + 1]{};
            if (SharedPitchService::write_scientific_name(key, name, sizeof(name))) {
                (void)detail.append("OVR:");
                (void)detail.append(name);
            }
        }
        break;
    }
    case SLATE_PARAMETER_PAGE_SEQ_RECORD:
        if (owner == timbre_ && linear.draft_length() == linear_phrase_capacity &&
            !line.append("FULL FIN/CANC", true))
            (void)line.append("FULL", true);
        break;
    case SLATE_PARAMETER_PAGE_SEQ_EDIT: {
        const bool draft_dirty = config.operation != nullptr && config.operation->phrase_draft_dirty();
        if (note_start != 0) {
            if (draft_dirty && !line.append("PUSH/BACK", true))
                write_display_row(display.cells, help_row, "EDIT", note_end + 1);
            else if (!draft_dirty && linear.pending(timbre_))
                (void)line.append("START", true);
        } else if (draft_dirty) (void)detail.append("PUSH=OK BACK=CANCEL");
        else if (linear.accepted_phrase(timbre_) == nullptr) (void)detail.append("EMPTY SEE STRUCT");
        else if (linear.pending(timbre_)) (void)detail.append("NEXT START");
        break;
    }
    case SLATE_PARAMETER_PAGE_SEQ_LINEAR_COND: {
        const auto* phrase = linear.accepted_phrase(timbre_);
        if (config.operation != nullptr && config.operation->phrase_draft_dirty()) {
            (void)detail.append("PUSH=OK BACK=CANCEL");
        } else if (phrase != nullptr) {
            (void)detail.append(linear_condition_map(*phrase, edit_index_[timbre_]).text());
        }
        break;
    }
    case SLATE_PARAMETER_PAGE_SEQ_EUCLID_COND: {
        const auto* prepared = linear.prepared_euclidean(timbre_);
        if (prepared != nullptr)
            (void)detail.append(euclidean_condition_map(*prepared, euclidean_step(prepared->controls)).text());
        break;
    }
    case SLATE_PARAMETER_PAGE_SEQ_STRUCTURE: {
        const auto* phrase = linear.accepted_phrase(timbre_);
        if (phrase == nullptr) (void)detail.append("EMPTY TURN LEN");
        else if (structure_action_ == SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_DELETE && phrase->length == 1)
            (void)detail.append("KEEP 1 CELL");
        else if (structure_action_ != SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_DELETE &&
                 phrase->length == linear_phrase_capacity)
            (void)detail.append("FULL");
        else
            (void)detail.append("PUSH APPLY");
        break;
    }
    default: break;
    }
    if (detail.used != 0) (void)line.append(detail.text, true);
    write_display_row(display.cells, help_row, line.text, status_column == 0 ? 0 : SLATE_DISPLAY_COLUMNS - line.used);
}

void slate::SoundPanel::render_performance_fields(ApplicationStatus& display, const SynthesisRuntime& synthesis,
                                                  PanelConfig config, SequencePageFilter pages, uint16_t page,
                                                  uint32_t& note_start, uint32_t& note_end) const {
    const auto& sequencer = synthesis.sequencer();
    const bool linear_mode = sequencer.linear_mode(timbre_);
    uint32_t previous_end = 0;
    for (uint8_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder) {
        const auto* binding = field_binding(page, 0, encoder);
        if (binding == nullptr) continue;
        if (!linear_mode && (binding->parameter_index == SLATE_PARAMETER_SEQUENCER_TRIGGER ||
                             binding->parameter_index == SLATE_PARAMETER_LINEAR_DIVISION ||
                             binding->parameter_index == SLATE_PARAMETER_LINEAR_RECORD_ROOT)) continue;
        if ((pages.acid && binding->parameter_index == SLATE_PARAMETER_LINEAR_GATE_PERCENT) ||
            (!sequencer.euclidean_direct_mode(timbre_) &&
             binding->parameter_index == SLATE_PARAMETER_EUCLIDEAN_MUTE)) continue;
        slate_parameter_value value{};
        const auto* available = performance_value(synthesis, binding->parameter_index, value,
                                                  config.operation) ? &value : nullptr;
        render_field(display.cells, previous_end, *binding, available, true,
                     numeric_display_cache_[encoder]);
        uint8_t key{};
        if (available != nullptr && note_annotation(synthesis, timbre_, binding->parameter_index, value, key)) {
            if (binding->parameter_index == SLATE_PARAMETER_LINEAR_STEP_OFFSET) note_start = previous_end;
            note_end = binding->lcd_end_column;
            render_note_name(display.cells, note_end, key);
        }
        previous_end = binding->lcd_end_column;
    }
}

void slate::SoundPanel::render_preset(ApplicationStatus& display, const SynthesisRuntime& synthesis,
                                     PanelConfig config) const {
    const bool program = preset_kind_ == preset::Kind::program;
    const bool system = preset_kind_ == preset::Kind::config;
    const bool save = config.operation != nullptr && config.operation->preset_save_mode();
    const bool previewing = auditioning(config.operation);
    const bool known = program_known();
    if (program && naming_bank(config.operation)) return render_bank_name(display, config);
    const char* bank_name = program && bank_name_.text[0] ? bank_name_.text : nullptr;
    if (program) {
        constexpr char heading[] = "PROGRAM ";
        write_display_row(display.cells, heading_row,
                          morph_b_browser_ ? "MORPH B " : previewing ? "PREVIEW " : heading);
        display.cells[sizeof(heading) - 1] = static_cast<char>('A' + timbre_);
        if (known || save) {
            const auto active = synthesis.bound_engine(timbre_);
            StatusLine engines{};
            if (!save && active != program_engine_) {
                engines.append(engine_label(active));
                engines.append(" > ");
            }
            engines.append(engine_label(save ? active : program_engine_));
            write_display_row(display.cells, heading_row, engines.text, sizeof(heading) + 1);
        }
        char selection[] = "P000 B000 S000";
        write_project_label(config.project, selection);
        write_bank_number(selection_.bank, selection + sizeof("P000 B") - 1);
        write_slot_number(selection_.slot, selection + sizeof("P000 B000 S") - 1);
        write_display_row(display.cells, selection_row, selection);
        if (known)
            write_display_row(display.cells, selection_row, preset::program_categories[program_name_.category],
                              sizeof(selection));
    } else if (system) {
        write_display_row(display.cells, heading_row, config.config_dirty ? "GENERAL*       START" :
                                                                            "GENERAL        START");
        slate_parameter_value value{};
        if (config.settings.read(timbre_, SLATE_PARAMETER_PRESET_STARTUP_PROJECT, value)) {
            char location[project_label_bytes]{};
            write_project_label(static_cast<uint8_t>(value.discrete - 1), location);
            write_display_row(display.cells, selection_row, value.discrete ? location : "INIT");
        }
        for (uint8_t encoder = third_encoder; encoder < SLATE_PANEL_ENCODERS; ++encoder) {
            const auto* binding = field_binding(SLATE_PARAMETER_PAGE_SETUP_GENERAL, 0, encoder);
            if (binding == nullptr) continue;
            const auto* current = config.settings.read(timbre_, binding->parameter_index, value)
                ? &value : nullptr;
            render_field(display.cells, encoder * encoder_columns, *binding, current, true,
                         numeric_display_cache_[encoder]);
        }
    } else {
        write_display_row(display.cells, heading_row, save ? "PROJECT SAVE" : "PROJECT LOAD");
        char selection[project_label_bytes + sizeof("Project ")]{"Project "};
        write_project_label(static_cast<uint8_t>(selection_.slot - 1), selection + sizeof("Project ") - 1);
        write_display_row(display.cells, selection_row, selection);
    }
    if (!system && slot_status_ != FatStatus::pending)
        write_display_row(display.cells, feedback_row, known ? program_name_.text :
            slot_status_ == FatStatus::missing ? "Empty slot" : storage_label(slot_status_));
    const bool searching = filter_.active() && preset_status_ == FatStatus::pending;
    const bool mismatch = morph_b_browser_ && known && synthesis.bound_engine(timbre_) != program_engine_;
    if (program && !save && !preset_submitted_ && !config.write_busy &&
        (searching || no_matches_ || (!previewing && !mismatch &&
         (preset_status_ == FatStatus::located || preset_status_ == FatStatus::missing)))) {
        if (searching || no_matches_)
            write_display_row(display.cells, feedback_row, searching ? "Searching bank" : "No matching sounds");
        StatusLine line{};
        line.append(morph_b_browser_ ? (filter_.engine == EngineId::unbound ? "E3:ALL  " : "E3:SAME ") : "E3:Mode ");
        line.append("E4:");
        line.append(filter_.choice ? preset::program_categories[filter_.category()] : "ALL");
        const bool named = bank_name && !searching && !no_matches_ &&
                           (bank_turned_ || (!filter_.active() && !morph_b_browser_));
        write_display_row(display.cells, help_row, named ? bank_name : line.text);
        return;
    }
    const char* help;
    if (preset_submitted_ || config.write_busy) help = save ? "BUSY Saving" : "BUSY Loading";
    else switch (preset_status_) {
    case FatStatus::confirmation: help = save ? "PUSH Overwrite" : "PUSH discard edits"; break;
    case FatStatus::pending: help = "Reading slot"; break;
    case FatStatus::saved: help = program ? "Saved        E4:Edit" : "Saved"; break;
    case FatStatus::loaded: help = "Loaded       E3:Mode"; break;
    case FatStatus::ready: help = system ? "PUSH Save Config" : "PUSH Retry"; break;
    case FatStatus::occupied:
    case FatStatus::missing:
    case FatStatus::located:
        if (save) help = program ? "PUSH Save    E4:Edit" : "PUSH Save";
        else if (preset_status_ != FatStatus::located) help = morph_b_browser_ ? "Empty slot" : "Empty        E3:Mode";
        else if (mismatch) help = "MISMATCH PUSH Load B";
        else help = previewing ? "PUSH Keep  BACK Undo" : "PUSH Load    E3:Mode";
        if (bank_name && bank_turned_ && !mismatch) help = bank_name;
        break;
    default: help = storage_label(preset_status_); break;
    }
    write_display_row(display.cells, help_row, help);
}

void slate::SoundPanel::render_bank_name(ApplicationStatus& display, PanelConfig config) const {
    write_display_row(display.cells, heading_row, "BANK NAME");
    char selection[] = "P000 B000";
    write_project_label(config.project, selection);
    write_bank_number(selection_.bank, selection + sizeof("P000 B") - 1);
    write_display_row(display.cells, selection_row, selection);
    if (bank_name_known_)
        write_display_row(display.cells, feedback_row, bank_name_.text[0] ? bank_name_.text : "(unnamed)");
    write_display_row(display.cells, help_row,
                      preset_submitted_ || config.write_busy ? "BUSY Saving" :
                      preset_status_ == FatStatus::pending ? "PUSH Rename  E3:Mode" :
                      preset_status_ == FatStatus::saved ? "Saved        E3:Mode" : storage_label(preset_status_));
}

void slate::SoundPanel::render_midi(ApplicationStatus& display, PanelConfig config) const {
    const bool targeted = midi_page_ == SLATE_PARAMETER_PAGE_MIDI_RECEIVE;
    const bool filters = midi_page_ == SLATE_PARAMETER_PAGE_MIDI_FILTERS;
    const bool ports = midi_page_ == SLATE_PARAMETER_PAGE_MIDI_PORTS;
    write_display_row(display.cells, heading_row, targeted ? "MIDI A " : "MIDI ");
    if (targeted) display.cells[sizeof("MIDI ") - 1] = static_cast<char>('A' + timbre_);
    write_display_row(display.cells, heading_row, slate_parameter_pages[midi_page_].label,
                      targeted ? sizeof("MIDI A ") - 1 : sizeof("MIDI ") - 1);
    if (rejected_) display.cells[SLATE_DISPLAY_COLUMNS - 1] = '!';
    else if (config.config_dirty) display.cells[SLATE_DISPLAY_COLUMNS - 1] = unsaved_mark;
    if (filters) {
        const auto& direction = midi_direction(midi_direction_);
        const auto& enable = slate_parameters[direction.enable];
        const auto mask = filter_mask(direction, midi_group_);
        slate_parameter_value groups{};
        const bool available = config.settings.read(timbre_, direction.groups, groups);
        const auto selected = groups.discrete & mask;
        write_display_row(display.cells, heading_row, direction.label, sizeof("MIDI FILTERS ") - 1);
        render_field_text(display.cells, encoder_columns, encoder_columns, "PORT", enable.compact_label);
        render_field_text(display.cells, (filter_group_encoder + 1) * encoder_columns, encoder_columns, "GRP",
                          midi_group_ == all_groups ? "ALL" : "");
        render_field_text(display.cells, (filter_value_encoder + 1) * encoder_columns, encoder_columns, "SET",
                          !available ? unavailable_value : selected == mask ? "ON" : selected ? "MIX" : "OFF");
        write_display_row(display.cells, help_row,
                          midi_group_ == all_groups ? "All groups" : preset::midi_group_labels[midi_group_ - 1].label);
        return;
    }
    uint32_t previous_end = 0;
    for (uint8_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder) {
        const auto* binding = field_binding(midi_page_, 0, encoder);
        if (binding == nullptr) continue;
        slate_parameter_value value{};
        const bool read = config.settings.read(timbre_, binding->parameter_index, value);
        if (ports) {
            const auto& direction = midi_direction(encoder);
            slate_parameter_value groups{};
            const char* summary = unavailable_value;
            if (read && config.settings.read(timbre_, direction.groups, groups))
                summary = !value.discrete ? "OFF" : direction.all_selected(groups.discrete) ? "ALL" :
                    groups.discrete ? "MIX" : "NONE";
            render_field_text(display.cells, binding->lcd_end_column, binding->lcd_end_column - previous_end,
                              slate_parameters[binding->parameter_index].compact_label, summary);
        } else render_field(display.cells, previous_end, *binding, read ? &value : nullptr, true,
                            numeric_display_cache_[encoder]);
        previous_end = binding->lcd_end_column;
    }
    write_display_row(display.cells, help_row, targeted ? "PUSH PORTS CLK=SYS" :
                      ports ? "PUSH FILTERS" :
                      midi_page_ == SLATE_PARAMETER_PAGE_MIDI_THRU ? "IN     PUSH CC SRC" : "MOD SRC PUSH RECEIVE");
}

slate::PanelAction slate::SoundPanel::turn_loop(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                                PanelEditObserver edit) {
    const auto* binding = field_binding(SLATE_PARAMETER_PAGE_TOOLS_LOOP, 0, event.control);
    slate_parameter_value value{};
    if (binding == nullptr || binding->read_only ||
        !loop_setting(synthesis, binding->parameter_index, value)) return PanelAction::none;
    const auto parameter = binding->parameter_index;
    const auto previous = value.discrete;
    rejected_ = !step_value(parameter, accelerated_detents(event, parameter), value) ||
                !synthesis.set_transport_setting(parameter, value, event.capture_us);
    if (!rejected_ && value.discrete != previous && parameter != SLATE_PARAMETER_TRANSPORT_LOOP) edit();
    return PanelAction::redraw;
}

bool slate::SoundPanel::loop_setting(const SynthesisRuntime& synthesis, uint32_t parameter,
                                     slate_parameter_value& value) const {
    slate_parameter_value bars{};
    if (parameter == SLATE_PARAMETER_TRANSPORT_LOOP &&
        synthesis.transport().read_setting(SLATE_PARAMETER_TRANSPORT_LOOP_BARS, bars) && bars.discrete == 0) {
        value.discrete = synthesis.sequencer().row_loop(timbre_) + 1;
        return true;
    }
    return synthesis.transport().read_setting(parameter, value);
}

void slate::SoundPanel::render_loop(ApplicationStatus& display, const SynthesisRuntime& synthesis) const {
    write_display_row(display.cells, heading_row, "TOOLS LOOP");
    if (rejected_) display.cells[SLATE_DISPLAY_COLUMNS - 1] = '!';
    const auto& transport = synthesis.transport();
    uint32_t previous_end = 0;
    for (uint8_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder) {
        const auto* binding = field_binding(SLATE_PARAMETER_PAGE_TOOLS_LOOP, 0, encoder);
        if (binding == nullptr) continue;
        slate_parameter_value value{};
        const bool read = loop_setting(synthesis, binding->parameter_index, value);
        render_field(display.cells, previous_end, *binding, read ? &value : nullptr, true,
                     numeric_display_cache_[encoder]);
        previous_end = binding->lcd_end_column;
    }
    slate_parameter_value bars{};
    if (!transport.read_setting(SLATE_PARAMETER_TRANSPORT_LOOP_BARS, bars)) return;
    char text[] = "BAR 00/00 PUSH RESET";
    if (bars.discrete == 0) {
        write_display_row(display.cells, help_row, "A PASSES  PUSH RESET");
        display.cells[help_row * SLATE_DISPLAY_COLUMNS] = static_cast<char>('A' + timbre_);
    } else if (bars.discrete > 1) {
        write_decimal_digits(text + loop_bar_digits_offset, loop_bar_digits, transport.observed_bar() + 1u);
        write_decimal_digits(text + loop_bars_digits_offset, loop_bar_digits, static_cast<uint32_t>(bars.discrete));
        write_display_row(display.cells, help_row, text);
    } else write_display_row(display.cells, help_row, "PUSH RESET");
}

slate::SoundPanel::EditorPageKind slate::SoundPanel::editor_page_kind(uint16_t page) const {
    if (view_page_ == page) return EditorPageKind::graph;
    switch (page) {
    case SLATE_PARAMETER_PAGE_PERF_MORPH: return EditorPageKind::morph;
    case SLATE_PARAMETER_PAGE_PERF_RANDOM:
    case SLATE_PARAMETER_PAGE_PERF_RANDOM_GROUPS: return EditorPageKind::random;
    case SLATE_PARAMETER_PAGE_MOD_ROUTES: return EditorPageKind::routes;
    case SLATE_PARAMETER_PAGE_MOD_STEPS: return EditorPageKind::steps;
    case SLATE_PARAMETER_PAGE_SOUND_WT_BANK: return EditorPageKind::banks;
    default: return EditorPageKind::fields;
    }
}

bool slate::SoundPanel::editor_busy(const SynthesisRuntime& synthesis, PanelConfig config) const {
    return synthesis.binding_transition_pending(timbre_) || (config.banks.loading && config.banks.timbre == timbre_);
}

const slate_parameter_ui* slate::SoundPanel::editor_binding(const ControlSnapshot& snapshot, PanelConfig config,
                                                             uint16_t page,
                                                             slate_parameter_gesture alternate, uint8_t encoder,
                                                             slate_parameter_ui& route_binding) const {
    const auto engine_mask = snapshot.modulation.layout->engine_mask;
    if (page != SLATE_PARAMETER_PAGE_SOUND_FM_ROUTES)
        return sound_field_binding(snapshot, page, encoder, field_gesture(alternate, page, engine_mask, encoder),
                                   page_member(page));
    const auto* algorithm = selected_fm_algorithm(display_controls(snapshot, config));
    const auto parameter = algorithm == nullptr ? SLATE_PARAMETER_COUNT :
        fm_route_parameter(*algorithm, fm_route_part_[timbre_], encoder);
    if (parameter >= SLATE_PARAMETER_COUNT) return nullptr;
    route_binding = indexed_field_binding(parameter, page, engine_mask, encoder);
    return &route_binding;
}

bool slate::SoundPanel::editor_field(EditorField& field, const SynthesisRuntime& synthesis,
                                     const ControlSnapshot& snapshot, PanelConfig config, uint16_t page,
                                     slate_parameter_gesture alternate, uint8_t encoder, bool busy) const {
    field.binding = editor_binding(snapshot, config, page, alternate, encoder, field.route_binding);
    if (field.binding == nullptr && page == SLATE_PARAMETER_PAGE_SOUND_FM_ROUTES) return false;
    if (field.binding != nullptr) {
        const auto parameter = field.binding->parameter_index;
        if (parameter == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE) {
            if (synthesis.engine_selection(timbre_, field.choice)) {
                const bool changed = !busy && engine_choice_ != no_engine_choice &&
                    engine_choice_generation_ == synthesis.sound_incarnation(timbre_) &&
                    field.choice.discrete != engine_choice_;
                field.failed = changed && engine_choice_submitted_;
                field.draft = changed && !engine_choice_submitted_;
                if (field.draft) field.choice.discrete = engine_choice_;
                field.value = &field.choice;
            }
        } else if (parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE) {
            if (synthesis.read_performance_setting(timbre_, parameter, field.choice)) field.value = &field.choice;
        } else {
            field.value = authored_value(snapshot, config, parameter, field.authored);
            const auto frames = field.value == nullptr ? uint8_t{0} : frame_limit(snapshot, parameter);
            if (frames != 0) {
                field.choice.discrete = effective_wavetable_frame(static_cast<uint8_t>(field.value->discrete), frames);
                field.value = &field.choice;
            }
        }
    }
    if (field.binding == nullptr && page == SLATE_PARAMETER_PAGE_PERF_DYNAMICS)
        field.binding = field_binding(page, SLATE_PARAMETER_ENGINE_SUB, encoder);
    return field.binding != nullptr;
}

slate::RenderPreparation slate::SoundPanel::prepare_render(const SynthesisRuntime& synthesis, PanelConfig config) const {
    if (view_ != View::editor || show_performance()) return RenderPreparation::none;
    const auto* snapshot = edited_controls(synthesis, timbre_);
    if (snapshot == nullptr) return RenderPreparation::none;
    const auto engine_mask = snapshot->modulation.layout->engine_mask;
    synchronize_editor_layout(engine_mask, sequence_page_filter(synthesis.sequencer()));
    const auto page = editor_page(engine_mask);
    if (editor_page_kind(page) != EditorPageKind::fields) return RenderPreparation::none;
    if (update_page_position(page, engine_mask, {})) return RenderPreparation::filled;
    const bool busy = editor_busy(synthesis, config);
    const auto alternate = selected_gesture(*snapshot, config, page);
    for (uint8_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder) {
        EditorField field{};
        if (!editor_field(field, synthesis, *snapshot, config, page, alternate, encoder, busy)) continue;
        bool formatted = false;
        (void)field_text(*field.binding, field.value, numeric_display_cache_[encoder], &formatted);
        if (formatted) return RenderPreparation::filled;
    }
    return RenderPreparation::checked;
}

void slate::SoundPanel::render(ApplicationStatus& display, const SynthesisRuntime& synthesis, PanelConfig config) const {
    const auto* layout_snapshot = edited_controls(synthesis, timbre_);
    if (layout_snapshot != nullptr)
        synchronize_editor_layout(layout_snapshot->modulation.layout->engine_mask,
                                  sequence_page_filter(synthesis.sequencer()));
    for (char& cell : display.cells) cell = ' ';
    switch (view_) {
    case View::program_name: return render_program_name(display, config);
    case View::tools: return render_tools(display, config);
    case View::usb_audio: return render_usb_audio(display, config);
    case View::setup: return render_setup(display, config);
    case View::preset: return render_preset(display, synthesis, config);
    case View::confirm_maintenance: return render_confirm_maintenance(display);
    case View::midi: return render_midi(display, config);
    case View::loop: return render_loop(display, synthesis);
    default: break;
    }
    if (show_performance()) return render_performance(display, synthesis, config);
    const auto* snapshot = edited_controls(synthesis, timbre_);
    if (snapshot == nullptr) return;
    const auto& layout = *snapshot->modulation.layout;
    const auto page = editor_page(layout.engine_mask);
    const bool busy = editor_busy(synthesis, config);
    const bool load_failed = bank_failed_ && !busy && config.banks.timbre == timbre_ &&
        config.banks.result != FatStatus::loaded && config.banks.result != FatStatus::ready;
    const auto kind = editor_page_kind(page);
    if (kind == EditorPageKind::graph) {
        if (page == SLATE_PARAMETER_PAGE_SOUND_FM_ALGO) return render_algorithm_map(display.cells, display_controls(*snapshot, config), timbre_);
        return render_graph_view(display, *snapshot, display_controls(*snapshot, config), page, layout.engine_mask);
    }
    if (kind == EditorPageKind::morph) return render_morph_page(display, page, layout.engine_mask, busy, config);
    if (kind == EditorPageKind::random)
        return render_random_page(display, page, layout.engine_mask, busy, synthesis, config);
    if (kind == EditorPageKind::routes) return render_routes_page(display, *snapshot, page, busy, config);
    if (kind == EditorPageKind::steps) return render_steps_page(display, *snapshot, page, busy, config);
    if (kind == EditorPageKind::banks) return render_banks(display, synthesis, config);
    const bool velocity_page = page == SLATE_PARAMETER_PAGE_PERF_DYNAMICS;
    const bool fixed_columns = velocity_page || page == SLATE_PARAMETER_PAGE_PERF_KICK_MIX ||
                               page == SLATE_PARAMETER_PAGE_PERF_KICK_HIT;
    const auto alternate = selected_gesture(*snapshot, config, page);
    bool failed = false;
    bool draft = false;
    uint32_t previous_end = 0;
    for (uint8_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder) {
        EditorField field{};
        if (!editor_field(field, synthesis, *snapshot, config, page, alternate, encoder, busy)) continue;
        failed = failed || field.failed;
        draft = draft || field.draft;
        render_field(display.cells, previous_end, *field.binding, field.value, fixed_columns,
                     numeric_display_cache_[encoder]);
        previous_end = field.binding->lcd_end_column;
    }
    render_heading(display.cells, page, layout.engine_mask, rejected_ || failed, {}, page_member(page));
    if (busy) write_display_row(display.cells, help_row, "BUSY");
    else if (load_failed) write_display_row(display.cells, help_row, storage_label(config.banks.result));
    else if (draft) write_display_row(display.cells, help_row, "PUSH APPLY MENU BACK");
    else render_editor_help(display, synthesis, *snapshot, page, config);
}

void slate::SoundPanel::render_program_name(ApplicationStatus& display, PanelConfig config) const {
    const char* name_text = config.operation != nullptr ? config.operation->save_name().text : "";
    const bool bank = naming_bank(config.operation);
    write_display_row(display.cells, heading_row, "E1:Pos E2:Char");
    if (config.operation)
        write_display_row(display.cells, heading_row,
                          bank ? "BANK" : preset::program_categories[config.operation->save_name().category],
                          sizeof("E1:Pos E2:Char "));
    write_display_row(display.cells, selection_row, name_text);
    write_display_row(display.cells, feedback_row, "^", name_cursor_);
    write_display_row(display.cells, help_row, name_text[0] == ' ' ? "Change leading space" :
                      !name_text[0] ? "E2:Enter first char" : bank ? "E3:Del/Ins" : "E3:Del/Ins E4:Cat");
}

void slate::SoundPanel::render_tools(ApplicationStatus& display, PanelConfig config) const {
    const char* const tools[] = {"Panic", "Recovery", "Status", "Program", "Projects", "Loop", "Setup"};
    static_assert(sizeof(tools) / sizeof(*tools) == static_cast<uint8_t>(Tool::count));
    write_display_row(display.cells, heading_row, "TOOLS");
    write_display_row(display.cells, selection_row, tools[static_cast<uint8_t>(tool_)]);
    if (config.write_busy) write_display_row(display.cells, feedback_row, "BUSY");
    else if (silenced_) write_display_row(display.cells, feedback_row, "Notes cleared");
    write_display_row(display.cells, help_row, "E1 Select  Push Open");
}

void slate::SoundPanel::render_usb_audio(ApplicationStatus& display, PanelConfig config) const {
    write_display_row(display.cells, heading_row, "SETUP USB AUDIO");
    if (config.config_dirty) display.cells[SLATE_DISPLAY_COLUMNS - 1] = unsaved_mark;
    write_display_row(display.cells, selection_row, config.usb_audio.enabled ? "ON 48K 16BIT STEREO" : "OFF  MIDI ONLY");
    if (config.usb_audio.failed) write_display_row(display.cells, feedback_row, "USB ERROR");
    else if (config.usb_audio.reconnecting) write_display_row(display.cells, feedback_row, "USB RECONNECTING");
    else if (usb_audio_choice_ != config.usb_audio.enabled) {
        write_display_row(display.cells, feedback_row, usb_audio_choice_ ? "USB MIDI DROPS > ON" : "USB MIDI DROPS > OFF");
        write_display_row(display.cells, help_row, "PUSH Apply  BACK");
    } else {
        write_display_row(display.cells, help_row, "E1 OFF/ON");
    }
}

void slate::SoundPanel::render_setup(ApplicationStatus& display, PanelConfig config) const {
    if (setup_exit_prompt_) {
        write_display_row(display.cells, heading_row, "SAVE CONFIG?");
        write_display_row(display.cells, selection_row, "Settings changed");
        write_display_row(display.cells, help_row, "PUSH Save  BACK Keep");
        return;
    }
    const char* const sections[] = {"General", "USB Audio", "MIDI", "Save Config"};
    static_assert(sizeof(sections) / sizeof(*sections) == static_cast<uint8_t>(SetupSection::count));
    write_display_row(display.cells, heading_row, "SETUP");
    if (config.config_dirty) display.cells[SLATE_DISPLAY_COLUMNS - 1] = unsaved_mark;
    write_display_row(display.cells, selection_row, sections[static_cast<uint8_t>(setup_section_)]);
    write_display_row(display.cells, feedback_row, config.config_dirty ? "Unsaved changes" : "Saved");
    write_display_row(display.cells, help_row, "E1 Select  Push Open");
}

void slate::SoundPanel::render_confirm_maintenance(ApplicationStatus& display) const {
    write_display_row(display.cells, heading_row, "MAINTENANCE REQUEST");
    write_display_row(display.cells, selection_row, "Exit playback?");
    write_display_row(display.cells, feedback_row, "Unsaved edits lost");
    write_display_row(display.cells, help_row, "Push Confirm  Back");
}

void slate::SoundPanel::render_morph_page(ApplicationStatus& display, uint16_t page, uint8_t engine_mask, bool busy,
                                          PanelConfig config) const {
    render_heading(display.cells, page, engine_mask, rejected_);
    const auto* morph_binding = field_binding(page, engine_mask, first_encoder);
    slate_parameter_value morph_value{};
    morph_value.continuous = config.morph != nullptr ? config.morph->target(timbre_) : morph_amount_min;
    if (morph_binding != nullptr) {
        render_field(display.cells, 0, *morph_binding, &morph_value, true, numeric_display_cache_[first_encoder]);
    }
    char slot_text[sizeof("S000")]{"OFF"};
    const auto b_addr = config.morph != nullptr ? config.morph->b_address(timbre_) : preset::CatalogAddress{};
    if (b_addr.linked()) {
        slot_text[0] = 'S';
        write_slot_number(b_addr.slot, slot_text + 1);
        slot_text[sizeof(slot_text) - 1u] = '\0';
    }
    render_encoder_text(display.cells, second_encoder, "LOAD", slot_text);
    render_encoder_text(display.cells, third_encoder, "CLR", "B");
    if (busy) {
        write_display_row(display.cells, help_row, "BUSY");
        return;
    }
    const auto morph_state = config.morph != nullptr ? config.morph->state(timbre_) : MorphState::unloaded;
    if (morph_state == MorphState::engine_mismatch) {
        write_display_row(display.cells, help_row, "ENGINE MISMATCH");
    } else if (morph_state == MorphState::missing) {
        write_display_row(display.cells, help_row, "B MISSING");
    } else if (morph_clear_armed_) {
        write_display_row(display.cells, help_row, "PUSH:CLEAR B");
    } else if (morph_state == MorphState::active) {
        write_display_row(display.cells, help_row, "B:");
        write_display_row(display.cells, help_row, config.morph->b_name(timbre_).text, sizeof("B:") - 1u);
    } else {
        write_display_row(display.cells, help_row, "E2:LOAD B");
    }
    return;
}

void slate::SoundPanel::render_random_page(ApplicationStatus& display, uint16_t page, uint8_t engine_mask, bool busy,
                                           const SynthesisRuntime& synthesis, PanelConfig config) const {
    const auto* randomizer = config.randomizer;
    render_heading(display.cells, page, engine_mask,
                   rejected_ || (randomizer != nullptr && randomizer->failed(timbre_)));
    if (randomizer == nullptr || config.morph == nullptr) return;
    const auto& settings = randomizer->settings(timbre_);
    const auto shown = [&](uint8_t group) { return (settings.groups & group) != 0 ? "ON" : "OFF"; };
    if (page == SLATE_PARAMETER_PAGE_PERF_RANDOM_GROUPS) {
        for (uint8_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder)
            render_encoder_text(display.cells, encoder, random_group_fields[encoder].label,
                                shown(random_group_fields[encoder].group));
    } else {
        render_encoder_text(display.cells, first_encoder, "MODE",
                            random_mode_labels[static_cast<uint8_t>(settings.mode)]);
        char amount[sizeof("100%")]{"--"};
        if (settings.mode == RandomMode::mutate) {
            uint32_t digits = 1;
            for (uint32_t rest = settings.amount_percent; rest >= decimal_radix; rest /= decimal_radix) ++digits;
            write_decimal_digits(amount, digits, settings.amount_percent);
            amount[digits] = '%';
            amount[digits + 1u] = '\0';
        }
        render_encoder_text(display.cells, second_encoder, "AMT", amount);
        render_encoder_text(display.cells, fourth_encoder, "PERF", shown(SLATE_RANDOMIZE_GROUP_PERF));
    }
    if (busy) write_display_row(display.cells, help_row, "BUSY");
    else if (randomizer->active(timbre_)) write_display_row(display.cells, help_row, "ROLLING");
    else if (settings.mode == RandomMode::undo) write_display_row(display.cells, help_row, "PUSH:UNDO");
    else write_display_row(display.cells, help_row,
                           randomizer->can_undo(timbre_, synthesis, *config.morph) ? "PUSH:ROLL  UNDO:E1" : "PUSH:ROLL");
}

void slate::SoundPanel::render_routes_page(ApplicationStatus& display, const ControlSnapshot& snapshot, uint16_t page,
                                           bool busy, PanelConfig config) const {
    const uint8_t engine_mask = snapshot.modulation.layout->engine_mask;
    const uint8_t route = family_cursor_[timbre_][SLATE_PARAMETER_FAMILY_MOD_ROUTE];
    slate_parameter_value src_storage{}, dst_storage{}, depth_storage{}, algo_storage{};
    const auto* source = authored_value(snapshot, config, slate_modulation_route_source_parameters[route], src_storage);
    const auto* destination = authored_value(snapshot, config, slate_modulation_route_destination_parameters[route], dst_storage);
    const auto* depth = authored_value(snapshot, config, slate_modulation_route_depth_parameters[route], depth_storage);
    const int32_t source_choice = source == nullptr ? SLATE_MODULATION_SOURCE_COUNT : source->discrete;
    const int32_t destination_choice = destination == nullptr ?
        SLATE_MODULATION_DESTINATION_COUNT : destination->discrete;
    const auto* algo_val = engine_mask == SLATE_PARAMETER_ENGINE_FM ?
        authored_value(snapshot, config, SLATE_PARAMETER_ENGINE_FM_ALGORITHM, algo_storage) : nullptr;
    const auto* algorithm = algo_val == nullptr ? nullptr : slate::fm_algorithm_choice(algo_val->discrete);
    const bool invalid_route = depth != nullptr && depth->continuous != 0 &&
        !slate::modulation_route_available_for_algorithm(engine_mask, source_choice, destination_choice, algorithm);
    render_heading(display.cells, page, engine_mask, rejected_ || invalid_route);
    char cursor[sizeof("24/24")]{};
    format_indexed_cursor(cursor, family_cursor_[timbre_][SLATE_PARAMETER_FAMILY_MOD_ROUTE], SLATE_MODULATION_ROUTE_COUNT);
    render_field_text(display.cells, encoder_columns, encoder_columns, "ROW", cursor);
    for (uint8_t encoder = second_encoder; encoder <= fourth_encoder; ++encoder) {
        const uint16_t parameter = modulation_route_parameter(family_cursor_[timbre_][SLATE_PARAMETER_FAMILY_MOD_ROUTE], encoder);
        if (parameter >= SLATE_PARAMETER_COUNT) continue;
        slate_parameter_value value_storage{};
        const auto* value = authored_value(snapshot, config, parameter, value_storage);
        const auto binding = indexed_field_binding(parameter, page, engine_mask, encoder);
        render_field(display.cells, static_cast<uint32_t>(encoder) * encoder_columns, binding,
                     value, true, numeric_display_cache_[encoder]);
    }
    if (busy) write_display_row(display.cells, help_row, "BUSY");
    else if (invalid_route || rejected_) write_display_row(display.cells, help_row, "INVALID ROUTE");
    else write_display_row(display.cells, help_row, "E1 ROW E2 SRC E3 DST");
    return;
}

void slate::SoundPanel::render_steps_page(ApplicationStatus& display, const ControlSnapshot& snapshot, uint16_t page,
                                          bool busy, PanelConfig config) const {
    const uint8_t engine_mask = snapshot.modulation.layout->engine_mask;
    render_heading(display.cells, page, engine_mask, rejected_);
    char cursor[sizeof("16/16")]{};
    format_indexed_cursor(cursor, family_cursor_[timbre_][SLATE_PARAMETER_FAMILY_MOD_SEQUENCE_STEP], SLATE_MODULATION_SEQUENCE_STEP_COUNT);
    render_field_text(display.cells, encoder_columns, encoder_columns, "POS", cursor);
    const uint16_t parameter = slate_modulation_sequence_step_parameters[family_cursor_[timbre_][SLATE_PARAMETER_FAMILY_MOD_SEQUENCE_STEP]];
    slate_parameter_value value_storage{};
    const auto* value = authored_value(snapshot, config, parameter, value_storage);
    const auto binding = indexed_field_binding(parameter, page, engine_mask, second_encoder);
    render_field(display.cells, static_cast<uint32_t>(second_encoder) * encoder_columns, binding,
                 value, true, numeric_display_cache_[second_encoder]);
    if (busy) write_display_row(display.cells, help_row, "BUSY");
    else write_display_row(display.cells, help_row, "E1 POS E2 VALUE");
    return;
}

void slate::SoundPanel::render_editor_help(ApplicationStatus& display, const SynthesisRuntime& synthesis,
                                           const ControlSnapshot& snapshot, uint16_t page, PanelConfig config) const {
    const uint8_t engine_mask = snapshot.modulation.layout->engine_mask;
    const auto controls = display_controls(snapshot, config);
    if (engine_mask == SLATE_PARAMETER_ENGINE_KICK &&
        (slate_parameter_pages[page].section == SLATE_PARAMETER_SECTION_SOUND ||
         slate_parameter_pages[page].section == SLATE_PARAMETER_SECTION_ENV ||
         slate_parameter_pages[page].section == SLATE_PARAMETER_SECTION_PERF)) {
        constexpr const char* names[] = {"OFF", "BODY", "PNCH", "CLIK"};
        const uint8_t solo = synthesis.solo_layer(timbre_);
        constexpr uint8_t prompt_column = 10;
        if (solo != 0) {
            write_display_row(display.cells, help_row, "SOLO ");
            write_display_row(display.cells, help_row, names[solo], sizeof("SOLO ") - 1);
        }
        const auto column = solo == 0 ? 0 : prompt_column;
        if (page == SLATE_PARAMETER_PAGE_PERF_KICK_MIX) {
            write_display_row(display.cells, help_row, "PUSH SOLO", column);
            if (solo == 0)
                write_display_row(display.cells, help_row, names[1], prompt_column);
        } else if (has_graph(page))
            write_display_row(display.cells, help_row, "PUSH GRAPH", prompt_column);
        else if (page == SLATE_PARAMETER_PAGE_SOUND_UTILITY || page == SLATE_PARAMETER_PAGE_SOUND_SYNTH_FILTER ||
                 page == SLATE_PARAMETER_PAGE_SOUND_FILTER) {
            const bool bypass = page == SLATE_PARAMETER_PAGE_SOUND_UTILITY && snapshot.prepared.utility.bypass();
            if (bypass) write_display_row(display.cells, help_row, "BYPASS", column);
            const auto* direct = control_parameter(controls, SLATE_PARAMETER_ENGINE_KICK_BODY_DIRECT);
            if ((!bypass || solo == 0) && direct != nullptr &&
                direct->discrete == SLATE_PARAMETER_ENGINE_KICK_BODY_DIRECT_ON)
                write_display_row(display.cells, help_row, "BODY DIR", prompt_column);
        }
    }
    else if (slate_parameter_pages[page].family == SLATE_PARAMETER_FAMILY_FM_OPERATOR) {
        constexpr char prompt[] = "PUSH OP";
        const uint8_t op = static_cast<uint8_t>(page_member(page) - 1u);
        char line[SLATE_DISPLAY_COLUMNS + 1]{};
        if (const auto* algorithm = selected_fm_algorithm(controls)) write_fm_role_tag(line, controls, *algorithm, op);
        write_display_row(display.cells, help_row, line);
        write_display_row(display.cells, help_row, prompt, SLATE_DISPLAY_COLUMNS - sizeof(prompt));
        display.cells[help_row * SLATE_DISPLAY_COLUMNS + SLATE_DISPLAY_COLUMNS - 1u] =
            static_cast<char>('1' + (op + 1u) % slate::fm_operator_count);
    }
    else if (slate_parameter_pages[page].family < SLATE_PARAMETER_FAMILY_COUNT) {
        constexpr char prompt[] = "PUSH: ";
        char next[SLATE_DISPLAY_COLUMNS + 1]{};
        const auto& current = slate_parameter_pages[page];
        for (uint32_t index = 0; current.label[index] != '\0' && index < SLATE_DISPLAY_COLUMNS; ++index) {
            if (current.label[index] == page_member_mark) {
                next[index] = static_cast<char>('0' + page_member(page) % current.family_members + 1);
                break;
            }
            next[index] = current.label[index];
        }
        write_display_row(display.cells, help_row, prompt);
        write_display_row(display.cells, help_row, next, sizeof(prompt) - 1u);
    }
    else if (const auto* binding = slate_parameter_page_gesture_binding(
                 page, engine_mask, first_parameter_slot, SLATE_PARAMETER_ANY_PROVIDER,
                 SLATE_PARAMETER_GESTURE_PUSH)) {
        const auto* value = control_parameter(controls, binding->parameter_index);
        const auto& descriptor = slate_parameters[binding->parameter_index];
        if (value != nullptr && descriptor.type == SLATE_PARAMETER_ENUM &&
            static_cast<uint32_t>(value->discrete) < descriptor.choice_count) {
            constexpr char prompt[] = "PUSH: ";
            const auto next = (static_cast<uint32_t>(value->discrete) + 1u) % descriptor.choice_count;
            write_display_row(display.cells, help_row, prompt);
            write_display_row(display.cells, help_row, descriptor.choices[next].label, sizeof(prompt) - 1u);
        }
    }
    else if (has_graph(page)) {
        constexpr char graph_prompt[] = "PUSH GRAPH";
        write_display_row(display.cells, help_row, graph_prompt, SLATE_DISPLAY_COLUMNS - (sizeof(graph_prompt) - 1u));
    }
    else if (page == SLATE_PARAMETER_PAGE_SOUND_FM_ALGO) {
        constexpr char map_prompt[] = "PUSH MAP";
        char line[SLATE_DISPLAY_COLUMNS + 1]{};
        if (const auto* algorithm = selected_fm_algorithm(controls)) write_fm_role_strip(line, controls, *algorithm);
        write_display_row(display.cells, help_row, line);
        write_display_row(display.cells, help_row, map_prompt, SLATE_DISPLAY_COLUMNS - (sizeof(map_prompt) - 1u));
    }
    else if (page == SLATE_PARAMETER_PAGE_SOUND_FM_ROUTES) {
        const auto* algorithm = selected_fm_algorithm(controls);
        const uint8_t parts = algorithm == nullptr ? 0u : fm_route_part_count(*algorithm);
        if (parts == 0) write_display_row(display.cells, help_row, "NO ROUTES");
        else if (parts > 1u) {
            char line[] = "PART 1/1  PUSH NEXT";
            line[sizeof("PART ") - 1u] = static_cast<char>('1' + fm_route_part_[timbre_] % parts);
            line[sizeof("PART 1/") - 1u] = static_cast<char>('0' + parts);
            write_display_row(display.cells, help_row, line);
        }
    }
    else if (page == SLATE_PARAMETER_PAGE_SOUND_UTILITY && snapshot.prepared.utility.bypass())
        write_display_row(display.cells, help_row, "BYPASS");
}
