/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PRESET_CODEC_H
#define SLATE_PRESET_CODEC_H

#include <cstddef>
#include "acid_pattern.h"
#include "sequencer_runtime.h"
#include "preset_layout.h"
#include "engine_banks.h"

namespace slate::preset {
struct CatalogAddress {
    uint8_t bank, slot;
    constexpr bool linked() const { return slot != 0; }
    constexpr bool operator==(CatalogAddress other) const { return bank == other.bank && slot == other.slot; }
    constexpr bool operator!=(CatalogAddress other) const { return !(*this == other); }
};
enum class Frame : uint8_t { local, portable };
enum class Result : uint8_t { idle, working, complete, bad_frame, bad_crc, unsupported_version, bad_payload };

struct Identity {
    Kind kind;
    Frame frame;
    uint16_t slot;
};

struct Sound {
    EngineId engine;
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT];
};

struct ProgramName {
    char text[program_name_bytes + 1]{"INIT"};
    uint8_t category{};
};
inline constexpr ProgramName unnamed_program{"Untitled"};
struct PatternName { char text[acid_pattern_name_capacity + 1]{"Untitled"}; };

inline constexpr uint8_t name_first_printable = '!';
inline constexpr uint8_t name_printable_min = ' ';
inline constexpr uint8_t name_printable_max = '~';

constexpr uint8_t name_min_char(uint8_t index) {
    return index == 0 ? name_first_printable : name_printable_min;
}

constexpr bool valid_name_char(uint8_t index, uint8_t byte) {
    if (index == 0) return byte >= name_first_printable && byte <= name_printable_max;
    return byte == 0 || (byte >= name_printable_min && byte <= name_printable_max);
}

constexpr char step_name_char(uint8_t index, char current, int32_t delta, char empty_base) {
    const int32_t first = name_min_char(index);
    const int32_t count = static_cast<int32_t>(name_printable_max) - first + 1;
    const int32_t base = current != 0 ? static_cast<unsigned char>(current) : static_cast<unsigned char>(empty_base);
    int32_t offset = (base - first + delta) % count;
    if (offset < 0) offset += count;
    return static_cast<char>(first + offset);
}

struct Candidate {
    ProgramName name;
    PatternName pattern_name;
    Sound sounds[timbre_count];
    union {
        LinearPhrase phrases[timbre_count];
        slate_parameter_value config_common[sizeof(config_shared) / sizeof(Field)];
        AcidPatternPayload pattern{};
    };
    AcidPatternPayload acid_working_patterns[timbre_count][acid_working_slot_count];
    uint8_t euclidean_conditions[timbre_count][euclidean_cell_count];
    // Zero is not a velocity: a default candidate starts every step at the generated default.
    EuclideanVelocities euclidean_velocities[timbre_count];
    slate_parameter_value project_common[sizeof(project_shared) / sizeof(Field)];
    union {
        slate_parameter_value project_part[timbre_count][sizeof(project_timbre) / sizeof(Field)];
        slate_parameter_value config_part[timbre_count][sizeof(config_timbre) / sizeof(Field)];
    };

    void select_scope(Kind kind) {
        if (kind == Kind::project) {
            phrases[0].length = 0;
            project_part[0][0].discrete = 0;
        } else if (kind == Kind::config) {
            config_common[0].discrete = 0;
            config_part[0][0].discrete = 0;
        } else if (kind == Kind::acid_pattern) {
            pattern.length = 0;
        } else if (kind == Kind::linear_pattern) {
            phrases[0].length = 0;
        } else if (kind == Kind::euclidean_pattern) {
            project_part[0][0].discrete = 0;
        }
    }
};

inline bool read_euclidean_rhythm(const Candidate& candidate, uint8_t timbre, EuclideanSettings& settings) {
    if (timbre >= timbre_count) return false;
    const auto& values = candidate.project_part[timbre];
    for (const auto& field : euclidean_rhythm)
        if (!slate_parameter_validate(field.parameter, values[field.index])) return false;
    const auto value = [&](uint16_t parameter) {
        for (const auto& field : euclidean_rhythm)
            if (field.parameter == parameter) return values[field.index].discrete;
        return int32_t{-1};
    };
    settings = {static_cast<uint8_t>(value(SLATE_PARAMETER_EUCLIDEAN_STEPS)),
                static_cast<uint8_t>(value(SLATE_PARAMETER_EUCLIDEAN_PULSES)),
                static_cast<uint8_t>(value(SLATE_PARAMETER_EUCLIDEAN_ROTATION)),
                static_cast<uint8_t>(value(SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION)),
                value(SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK) != 0,
                static_cast<uint8_t>(value(SLATE_PARAMETER_EUCLIDEAN_REFERENCE_STEPS)),
                static_cast<uint8_t>(value(SLATE_PARAMETER_EUCLIDEAN_REFERENCE_PULSES)),
                static_cast<uint8_t>(value(SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM)),
                {}, {}};
    for (uint8_t step = 0; step < euclidean_cell_count; ++step) {
        settings.conditions[step] = candidate.euclidean_conditions[timbre][step];
        settings.velocities[step] = candidate.euclidean_velocities[timbre][step];
    }
    return valid_euclidean_settings(settings);
}

inline void store_euclidean_rhythm(Candidate& candidate, uint8_t timbre, const EuclideanSettings& settings) {
    for (const auto& field : euclidean_rhythm) {
        auto& value = candidate.project_part[timbre][field.index];
        switch (field.parameter) {
        case SLATE_PARAMETER_EUCLIDEAN_STEPS: value.discrete = settings.steps; break;
        case SLATE_PARAMETER_EUCLIDEAN_PULSES: value.discrete = settings.pulses; break;
        case SLATE_PARAMETER_EUCLIDEAN_ROTATION: value.discrete = settings.rotation; break;
        case SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION: value.discrete = settings.source_division; break;
        case SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK: value.discrete = settings.density_locked; break;
        case SLATE_PARAMETER_EUCLIDEAN_REFERENCE_STEPS: value.discrete = settings.reference_steps; break;
        case SLATE_PARAMETER_EUCLIDEAN_REFERENCE_PULSES: value.discrete = settings.reference_pulses; break;
        default: break;
        }
    }
    for (uint8_t step = 0; step < euclidean_cell_count; ++step) {
        candidate.euclidean_conditions[timbre][step] = settings.conditions[step];
        candidate.euclidean_velocities[timbre][step] = settings.velocities[step];
    }
}

inline bool valid_project_euclidean_timbre(const Candidate& candidate, uint8_t timbre) {
    EuclideanSettings settings{};
    return read_euclidean_rhythm(candidate, timbre, settings);
}

inline bool valid_project_euclidean_settings(const Candidate& candidate) {
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if (!valid_project_euclidean_timbre(candidate, timbre)) return false;
    return true;
}

constexpr uint16_t initial_version = 1;
constexpr uint16_t codec_slice_bytes = 16;
static_assert(slot_max <= UINT8_MAX && project_count <= UINT8_MAX, "Catalog and project addresses are octets");
constexpr uint8_t shared_target = timbre_count;
static_assert(euclidean_cell_count == euclidean_step_capacity,
              "Every Euclidean step stores one COND and one velocity byte");
static_assert(euclidean_cell_bytes > 1, "A Euclidean cell holds its COND byte then its velocity byte");
static_assert(sizeof(Candidate) <= candidate_budget_bytes, "Preset candidate exceeds its SRAM2 budget");

uint8_t encode_scalar(uint32_t parameter, ScalarCodec codec, slate_parameter_value validated, uint8_t* bytes);
bool decode_scalar(uint32_t parameter, ScalarCodec codec, const uint8_t* bytes, uint8_t size,
                   slate_parameter_value& value);
constexpr ScalarCodec scalar_codec(slate_parameter_type type) {
    return type == SLATE_PARAMETER_CONTINUOUS ? ScalarCodec::float32 :
           type == SLATE_PARAMETER_ENUM ? ScalarCodec::enum_token : ScalarCodec::int32;
}

inline constexpr uint8_t project_initialization_parts = 1 + 2 * timbre_count;
bool initialize_project_part(Candidate& candidate, uint8_t part, EngineId a = default_engine,
                             EngineId b = default_engine);
bool initialize_candidate(Candidate& candidate, Kind kind, EngineId a = default_engine,
                          EngineId b = default_engine);
uint32_t pattern_payload_crc32(const AcidPatternPayload& pattern);
uint32_t phrase_crc32(const LinearPhrase& phrase);
uint32_t euclidean_crc32(const EuclideanSettings& settings);
constexpr uint16_t portable_max_bytes(Kind kind) {
    if (kind == Kind::program) return program_portable_max_bytes;
    switch (kind) {
    case Kind::acid_pattern: return acid_pattern_portable_max_bytes;
    case Kind::linear_pattern: return linear_pattern_portable_max_bytes;
    case Kind::euclidean_pattern: return euclidean_pattern_portable_max_bytes;
    default: return 0;
    }
}
const slate_parameter_value* setting(const Candidate& candidate, Kind kind, uint16_t parameter, uint8_t target);
slate_parameter_value* setting(Candidate& candidate, Kind kind, uint16_t parameter, uint8_t target);
inline constexpr CatalogAddress initial_program_address{0, 1};
bool read_program_address(const Candidate& project, uint8_t timbre, CatalogAddress& address);
CatalogAddress program_address(const Candidate& project, uint8_t timbre);
bool store_program_address(Candidate& project, uint8_t timbre, CatalogAddress address);
bool read_morph_state(const Candidate& project, uint8_t timbre, CatalogAddress& address, float& amount);
bool store_morph_state(Candidate& project, uint8_t timbre, CatalogAddress address, float amount);

class Codec {
public:
    Result begin_read(Identity identity, size_t size, Candidate& candidate);
    Result read(const uint8_t* bytes, size_t size);

    // Keep the source immutable until complete. Each prepare call spends at most budget byte units.
    Result begin_write(Identity identity, const Candidate& source);
    bool prepare(size_t budget);
    size_t write(uint8_t* bytes, size_t capacity);

    Result result() const { return result_; }
    size_t encoded_size() const { return size_; }
    uint32_t checksum() const;
private:
    enum class Mode : uint8_t { reading, measuring, checksumming, emitting };
    enum class Part : uint8_t {
        sound, project_common, project_part, config_common, config_part, euclidean_rhythm
    };
    enum class Segment : uint8_t {
        field_count, field_header, field_value, sound_length, phrase_count, step_kind, note_values, acid_byte,
        euclidean_cell, name, done
    };

    void reset_payload();
    void start_list(Part part);
    void start_segment(Segment segment, uint8_t size);
    void advance_list();
    bool advance_segment();
    bool payload_byte(uint8_t& byte);
    bool make_segment();
    bool use_scalar();
    bool use_engine(slate_parameter_value value);
    bool finish_sound();
    bool finish_step();
    void finish_phrase();
    bool finish_euclidean_cells();
    bool name_byte(const char* src, char* dst, uint8_t capacity, uint8_t& byte);
    bool pattern_payload_byte(uint8_t& byte);
    bool parse_header();
    void make_header();
    size_t header_size() const;
    size_t crc_offset() const;

    Identity identity_{};
    Candidate* destination_ = nullptr;
    const Candidate* source_ = nullptr;
    size_t size_ = 0;
    uint32_t crc_ = 0;
    uint32_t payload_size_ = 0;
    uint32_t payload_position_ = 0;
    uint32_t sound_start_ = 0;
    uint32_t sound_end_ = 0;
    uint16_t sound_lengths_[timbre_count]{};
    uint8_t header_[local_header_bytes]{};
    uint8_t header_position_ = 0;
    uint8_t segment_[value_max_bytes > field_header_bytes ? value_max_bytes : field_header_bytes]{};
    uint8_t segment_size_ = 0;
    uint8_t segment_position_ = 0;
    uint8_t field_size_ = 0;
    uint8_t timbre_ = 0;
    uint8_t step_count_ = 0;
    uint8_t step_index_ = 0;
    uint8_t acid_slot_index_ = 0;
    uint8_t cell_index_ = 0;
    uint16_t acid_byte_index_ = 0;
    LinearStep step_{};
    slate_parameter_value scalar_{};
    Part part_{};
    Segment state_ = Segment::done;
    Mode mode_{};
    Result result_ = Result::idle;
    EngineId engines_[timbre_count]{};
    const Field* fields_ = nullptr;
    uint16_t field_count_ = 0;
    uint16_t field_index_ = 0;
    const Field* field_ = nullptr;
    const slate_parameter_value* source_values_ = nullptr;
    slate_parameter_value* destination_values_ = nullptr;
    UtilityFilterRequest utility_{};
    bool utility_owned_{};
    bool in_embedded_sound_ = false;
    bool unknown_version_ = false;
    bool bad_semantics_ = false;
};
static_assert(sizeof(Codec) <= service_budget_bytes, "Preset codec exceeds the service state budget");
}
#endif
