/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "preset_codec.h"
#include "bytes_equal.h"
#include "production_engines.h"

#include <climits>
#include <cstring>

namespace slate::preset {
namespace {
constexpr uint8_t local_magic[] = {'S', 'L', 'T', 'R'};
constexpr uint8_t portable_magic[] = {'S', 'L', 'P', 'O'};
constexpr uint8_t version_offset = sizeof(local_magic);
constexpr uint8_t kind_offset = 6;
constexpr uint8_t reserved_offset = 7;
constexpr uint8_t slot_offset = 8;
constexpr uint8_t local_reserved_offset = 10;
constexpr uint8_t portable_length_offset = 8;
constexpr uint8_t field_codec_offset = 2;
constexpr uint8_t field_length_offset = 3;
constexpr uint8_t i16_bytes = sizeof(uint16_t);
constexpr uint8_t i32_bytes = sizeof(uint32_t);
constexpr uint8_t octet_bits = 8;
constexpr uint8_t project_parts = 2;
constexpr uint32_t crc_xor = UINT32_MAX;
constexpr uint32_t crc_polynomial = 0xedb88320u;
enum class StepCode : uint8_t { note = 0, rest = 1, tie = 2 };
static_assert(CHAR_BIT == octet_bits && i32_bytes == scalar_bytes && sizeof(float) == scalar_bytes,
              "Preset records require 8-bit bytes and binary32");
static_assert(ProductionEngineSet::count == executable_engine_count, "Executable preset layouts are incomplete");
static_assert(asset_ref_bytes == sizeof(uint8_t) && wavetable_format::max_banks == UINT8_MAX + 1,
              "Bank references are octets");
static_assert(timbre_count == project_parts, "Project framing stores A and B");

constexpr auto scalar_token_max_bytes = value_max_bytes > SLATE_PARAMETER_MIDI_PUBLIC_SCALAR_MAX_BYTES ?
    value_max_bytes : SLATE_PARAMETER_MIDI_PUBLIC_SCALAR_MAX_BYTES;

constexpr unsigned crc_nibble_bits = CHAR_BIT / 2;
constexpr uint32_t crc_nibble_mask = (1u << crc_nibble_bits) - 1u;
struct CrcNibbleTable {
    uint32_t entry[1u << crc_nibble_bits];
};
constexpr CrcNibbleTable make_crc_nibble_table() {
    CrcNibbleTable table{};
    for (uint32_t nibble = 0; nibble <= crc_nibble_mask; ++nibble) {
        uint32_t crc = nibble;
        for (unsigned bit = 0; bit < crc_nibble_bits; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) == 0 ? 0u : crc_polynomial);
        table.entry[nibble] = crc;
    }
    return table;
}
constexpr CrcNibbleTable crc_nibble_table = make_crc_nibble_table();

uint32_t crc_byte(uint32_t crc, uint8_t value) {
    crc ^= value;
    for (unsigned nibble = 0; nibble < CHAR_BIT / crc_nibble_bits; ++nibble)
        crc = (crc >> crc_nibble_bits) ^ crc_nibble_table.entry[crc & crc_nibble_mask];
    return crc;
}

// True when the choice token spells exactly the given nonempty bytes. Size and last byte reject first: large
// choice lists share long prefixes (ratio_1_8 .. ratio_16_1).
bool token_matches(const slate_parameter_choice& choice, const uint8_t* bytes, uint8_t size) {
    return choice.name_size == size && static_cast<uint8_t>(choice.name[size - 1u]) == bytes[size - 1u] &&
           bytes_equal(reinterpret_cast<const uint8_t*>(choice.name), bytes, size - 1u);
}

uint16_t payload_max(Kind kind) {
    switch (kind) {
    case Kind::project: return project_payload_max_bytes;
    case Kind::config: return config_payload_max_bytes;
    case Kind::bank_name: return program_name_bytes;
    default: return portable_max_bytes(kind) ? portable_max_bytes(kind) - portable_header_bytes : 0;
    }
}

uint16_t wire_payload_max(Identity id) {
    return id.frame == Frame::local ? local_max_bytes(id.kind) - local_header_bytes : payload_max(id.kind);
}

bool valid_identity(Identity identity) {
    if (payload_max(identity.kind) == 0) return false;
    switch (identity.frame) {
    case Frame::local:
        if (identity.kind == Kind::config) return identity.slot == config_slot;
        return identity.slot > 0 && identity.slot <= slot_count(identity.kind);
    case Frame::portable:
        return (identity.kind == Kind::program || pattern_kind(identity.kind)) && identity.slot == 0;
    }
    return false;
}

template<size_t Count>
bool defaults(const Field (&fields)[Count], slate_parameter_value* values, uint32_t context) {
    for (const auto& field : fields)
        if (!slate_parameter_default(field.parameter, context, &values[field.index])) return false;
    return true;
}

template<size_t Count>
const slate_parameter_value* lookup(const Field (&fields)[Count], const slate_parameter_value* values,
                                    uint16_t parameter) {
    for (const auto& field : fields)
        if (field.parameter == parameter) return &values[field.index];
    return nullptr;
}

bool default_euclidean_cells(uint8_t (&conditions)[euclidean_cell_count], EuclideanVelocities& velocities,
                             uint32_t context) {
    slate_parameter_value condition{};
    slate_parameter_value velocity{};
    if (!slate_parameter_default(SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION, context, &condition) ||
        !slate_parameter_default(SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY, context, &velocity)) return false;
    for (auto& value : conditions) value = static_cast<uint8_t>(condition.discrete);
    for (uint8_t step = 0; step < euclidean_cell_count; ++step) velocities[step] = static_cast<uint8_t>(velocity.discrete);
    return true;
}

bool unbound_defaults(const EngineRegistryEntry& engine, const EngineBinding& binding,
                      slate_parameter_value* values) {
    for (uint16_t i = 0; i < binding.unbound_count; ++i)
        if (!generated_default(engine, binding.unbound[i], values[binding.unbound[i]])) return false;
    return true;
}

bool initialize_sound(Sound& sound, EngineId id) {
    const auto* entry = compiled_engine(id);
    if (entry == nullptr || !generated_defaults(*entry, sound.values)) return false;
    sound.engine = id;
    return true;
}

bool valid_project_sequences(const Candidate& candidate, uint8_t timbre) {
    return valid_project_euclidean_timbre(candidate, timbre);
}

constexpr uint8_t target_context(uint8_t target, Kind kind) {
    if (kind == Kind::config)
        return target == 0 ? SLATE_PARAMETER_SYSTEM_TARGET_A : SLATE_PARAMETER_SYSTEM_TARGET_B;
    return target == 0 ? SLATE_PARAMETER_PERFORMANCE_TARGET_A : SLATE_PARAMETER_PERFORMANCE_TARGET_B;
}
}

uint8_t encode_scalar(uint32_t parameter, ScalarCodec codec, slate_parameter_value value, uint8_t* bytes) {
    if (codec == ScalarCodec::asset_ref) {
        bytes[0] = static_cast<uint8_t>(value.discrete);
        return asset_ref_bytes;
    }
    if (codec == ScalarCodec::enum_token) {
        const auto& choice = slate_parameters[parameter].choices[value.discrete];
        std::memcpy(bytes, choice.name, choice.name_size);
        return choice.name_size;
    }
    uint32_t bits;
    if (codec == ScalarCodec::float32) std::memcpy(&bits, &value.continuous, scalar_bytes);
    else std::memcpy(&bits, &value.discrete, scalar_bytes);
    store_le(bytes, scalar_bytes, bits);
    return scalar_bytes;
}

bool decode_scalar(uint32_t parameter, ScalarCodec codec, const uint8_t* bytes, uint8_t size,
                   slate_parameter_value& value) {
    if (codec == ScalarCodec::enum_token) {
        if (size == 0 || size > scalar_token_max_bytes) return false;
        const auto& descriptor = slate_parameters[parameter];
        size_t choice = 0;
        for (; choice < descriptor.choice_count; ++choice) {
            if (token_matches(descriptor.choices[choice], bytes, size)) break;
        }
        if (choice == descriptor.choice_count) return false;
        value.discrete = static_cast<int32_t>(choice);
    } else if (codec == ScalarCodec::asset_ref) {
        if (size != asset_ref_bytes) return false;
        value.discrete = bytes[0];
    } else {
        if (size != scalar_bytes) return false;
        const auto bits = load_le(bytes, scalar_bytes);
        if (codec == ScalarCodec::float32) std::memcpy(&value.continuous, &bits, scalar_bytes);
        else std::memcpy(&value.discrete, &bits, scalar_bytes);
    }
    return slate_parameter_validate(parameter, value);
}

bool initialize_project_part(Candidate& candidate, uint8_t part, EngineId a, EngineId b) {
    if (part >= project_initialization_parts) return false;
    if (part == 0)
        return compatible_engine_pair(a, b) &&
               defaults(project_shared, candidate.project_common, SLATE_PARAMETER_RUNTIME_STARTUP) &&
               initialize_acid_pattern(candidate.acid_working_patterns[0][0]);
    if (part > timbre_count) {
        const uint8_t timbre = part - 1 - timbre_count;
        return initialize_sound(candidate.sounds[timbre], timbre == 0 ? a : b);
    }
    const uint8_t timbre = part - 1;
    candidate.phrases[timbre].length = 0;
    if (!default_euclidean_cells(candidate.euclidean_conditions[timbre], candidate.euclidean_velocities[timbre],
                                 target_context(timbre, Kind::project)) ||
        !defaults(project_timbre, candidate.project_part[timbre], target_context(timbre, Kind::project))) return false;
    for (auto& slot : candidate.acid_working_patterns[timbre]) slot = candidate.acid_working_patterns[0][0];
    return true;
}

bool initialize_candidate(Candidate& candidate, Kind kind, EngineId a, EngineId b) {
    candidate.select_scope(kind);
    switch (kind) {
    case Kind::program:
        candidate.name = {};
        return initialize_sound(candidate.sounds[0], a);
    case Kind::bank_name:
        candidate.name = {};
        return true;
    case Kind::project:
        for (uint8_t part = 0; part < project_initialization_parts; ++part)
            if (!initialize_project_part(candidate, part, a, b)) return false;
        return true;
    case Kind::config:
        if (!defaults(config_shared, candidate.config_common, SLATE_PARAMETER_RUNTIME_STARTUP)) return false;
        for (uint8_t i = 0; i < timbre_count; ++i)
            if (!defaults(config_timbre, candidate.config_part[i], target_context(i, kind))) return false;
        return true;
    case Kind::acid_pattern:
        candidate.pattern_name = {};
        return initialize_acid_pattern(candidate.pattern);
    case Kind::linear_pattern:
        candidate.pattern_name = {};
        candidate.phrases[0].length = 0;
        return true;
    case Kind::euclidean_pattern:
        candidate.pattern_name = {};
        return default_euclidean_cells(candidate.euclidean_conditions[0], candidate.euclidean_velocities[0],
                                       target_context(0, Kind::project)) &&
               defaults(project_timbre, candidate.project_part[0], target_context(0, Kind::project));
    }
    return false;
}

uint32_t pattern_payload_crc32(const AcidPatternPayload& pattern) {
    uint32_t crc = crc_xor;
    for (uint16_t index = 0; index < acid_pattern_payload_bytes; ++index)
        crc = crc_byte(crc, acid_pattern_byte(pattern, index));
    return crc ^ crc_xor;
}

uint32_t euclidean_crc32(const EuclideanSettings& settings) {
    const uint8_t bytes[] = {settings.steps, settings.pulses, settings.rotation, settings.source_division,
                             static_cast<uint8_t>(settings.density_locked), settings.reference_steps,
                             settings.reference_pulses, settings.velocity_random};
    uint32_t crc = crc_xor;
    for (const auto byte : bytes) crc = crc_byte(crc, byte);
    for (const auto condition : settings.conditions) crc = crc_byte(crc, condition);
    for (const auto velocity : settings.velocities) crc = crc_byte(crc, velocity);
    return crc ^ crc_xor;
}

uint32_t phrase_crc32(const LinearPhrase& phrase) {
    uint32_t crc = crc_byte(crc_xor, phrase.length);
    for (uint8_t index = 0; index < phrase.length && index < linear_phrase_capacity; ++index) {
        const auto& step = phrase.steps[index];
        crc = crc_byte(crc, static_cast<uint8_t>(step.kind));
        crc = crc_byte(crc, static_cast<uint8_t>(step.offset));
        crc = crc_byte(crc, step.velocity);
        crc = crc_byte(crc, step.condition);
    }
    return crc ^ crc_xor;
}

const slate_parameter_value* setting(const Candidate& candidate, Kind kind, uint16_t parameter, uint8_t target) {
    if (target > shared_target) return nullptr;
    if (kind == Kind::project)
        return target == shared_target ? lookup(project_shared, candidate.project_common, parameter)
                                      : lookup(project_timbre, candidate.project_part[target], parameter);
    if (kind == Kind::config)
        return target == shared_target ? lookup(config_shared, candidate.config_common, parameter)
                                      : lookup(config_timbre, candidate.config_part[target], parameter);
    if (kind == Kind::euclidean_pattern && target == 0)
        return lookup(euclidean_rhythm, candidate.project_part[0], parameter);
    return nullptr;
}

slate_parameter_value* setting(Candidate& candidate, Kind kind, uint16_t parameter, uint8_t target) {
    return const_cast<slate_parameter_value*>(
        setting(static_cast<const Candidate&>(candidate), kind, parameter, target));
}

bool read_program_address(const Candidate& project, uint8_t timbre, CatalogAddress& address) {
    const auto* bank = setting(project, Kind::project, SLATE_PARAMETER_PROGRAM_BANK, timbre);
    const auto* slot = setting(project, Kind::project, SLATE_PARAMETER_PROGRAM_SLOT, timbre);
    if (bank == nullptr || slot == nullptr ||
        !slate_parameter_validate(SLATE_PARAMETER_PROGRAM_BANK, *bank) ||
        !slate_parameter_validate(SLATE_PARAMETER_PROGRAM_SLOT, *slot)) return false;
    address = {static_cast<uint8_t>(bank->discrete), static_cast<uint8_t>(slot->discrete)};
    return true;
}

CatalogAddress program_address(const Candidate& project, uint8_t timbre) {
    CatalogAddress address{};
    return read_program_address(project, timbre, address) ? address : initial_program_address;
}

bool store_program_address(Candidate& project, uint8_t timbre, CatalogAddress address) {
    auto* bank = setting(project, Kind::project, SLATE_PARAMETER_PROGRAM_BANK, timbre);
    auto* slot = setting(project, Kind::project, SLATE_PARAMETER_PROGRAM_SLOT, timbre);
    if (bank == nullptr || slot == nullptr) return false;
    slate_parameter_value next_bank{}, next_slot{};
    next_bank.discrete = address.bank;
    next_slot.discrete = address.slot;
    if (!slate_parameter_validate(SLATE_PARAMETER_PROGRAM_BANK, next_bank) ||
        !slate_parameter_validate(SLATE_PARAMETER_PROGRAM_SLOT, next_slot)) return false;
    *bank = next_bank;
    *slot = next_slot;
    return true;
}

bool read_morph_state(const Candidate& project, uint8_t timbre, CatalogAddress& address, float& amount) {
    const auto* bank = setting(project, Kind::project, SLATE_PARAMETER_MORPH_PROGRAM_BANK, timbre);
    const auto* slot = setting(project, Kind::project, SLATE_PARAMETER_MORPH_PROGRAM_SLOT, timbre);
    const auto* morph = setting(project, Kind::project, SLATE_PARAMETER_MORPH_AMOUNT, timbre);
    if (bank == nullptr || slot == nullptr || morph == nullptr ||
        !slate_parameter_validate(SLATE_PARAMETER_MORPH_PROGRAM_BANK, *bank) ||
        !slate_parameter_validate(SLATE_PARAMETER_MORPH_PROGRAM_SLOT, *slot) ||
        !slate_parameter_validate(SLATE_PARAMETER_MORPH_AMOUNT, *morph))
        return false;
    address = {static_cast<uint8_t>(bank->discrete), static_cast<uint8_t>(slot->discrete)};
    amount = morph->continuous;
    return true;
}

bool store_morph_state(Candidate& project, uint8_t timbre, CatalogAddress address, float amount) {
    auto* bank = setting(project, Kind::project, SLATE_PARAMETER_MORPH_PROGRAM_BANK, timbre);
    auto* slot = setting(project, Kind::project, SLATE_PARAMETER_MORPH_PROGRAM_SLOT, timbre);
    auto* morph = setting(project, Kind::project, SLATE_PARAMETER_MORPH_AMOUNT, timbre);
    if (bank == nullptr || slot == nullptr || morph == nullptr) return false;
    slate_parameter_value next_bank{}, next_slot{}, next_morph{};
    next_bank.discrete = address.bank;
    next_slot.discrete = address.slot;
    next_morph.continuous = amount;
    if (!slate_parameter_validate(SLATE_PARAMETER_MORPH_PROGRAM_BANK, next_bank) ||
        !slate_parameter_validate(SLATE_PARAMETER_MORPH_PROGRAM_SLOT, next_slot) ||
        !slate_parameter_validate(SLATE_PARAMETER_MORPH_AMOUNT, next_morph))
        return false;
    *bank = next_bank;
    *slot = next_slot;
    *morph = next_morph;
    return true;
}

size_t Codec::header_size() const {
    return identity_.frame == Frame::local ? local_header_bytes : portable_header_bytes;
}

size_t Codec::crc_offset() const { return header_size() - i32_bytes; }

uint32_t Codec::checksum() const {
    return result_ == Result::complete ? load_le(header_ + crc_offset(), i32_bytes) : 0;
}

Result Codec::begin_read(Identity identity, size_t size, Candidate& candidate) {
    *this = {};
    identity_ = identity;
    size_ = size;
    destination_ = &candidate;
    candidate.select_scope(identity.kind);
    crc_ = crc_xor;
    const size_t file_max = identity.frame == Frame::local ? size_t{local_max_bytes(identity.kind)}
        : size_t{payload_max(identity.kind)} + portable_header_bytes;
    result_ = valid_identity(identity) && size >= header_size() && size <= file_max
        ? Result::working : Result::bad_frame;
    return result_;
}

bool Codec::parse_header() {
    const bool local = identity_.frame == Frame::local;
    if (!bytes_equal(header_, local ? local_magic : portable_magic, sizeof(local_magic)) ||
        header_[kind_offset] != static_cast<uint8_t>(identity_.kind) || header_[reserved_offset] != 0)
        return false;
    if (local) {
        if (load_le(header_ + slot_offset, i16_bytes) != identity_.slot ||
            load_le(header_ + local_reserved_offset, i16_bytes) != 0) return false;
    }
    const auto version = load_le(header_ + version_offset, i16_bytes);
    if (version < initial_version) return false;
    unknown_version_ = version != initial_version;
    payload_size_ = load_le(header_ + (local ? local_length_offset : portable_length_offset), i32_bytes);
    if (payload_size_ != size_ - header_size() ||
        (!unknown_version_ && payload_size_ > wire_payload_max(identity_))) return false;
    if (!unknown_version_) reset_payload();
    return true;
}

Result Codec::read(const uint8_t* bytes, size_t size) {
    if (mode_ != Mode::reading || result_ != Result::working) return result_;
    if (size > size_ - header_position_ - payload_position_ || (size != 0 && bytes == nullptr))
        return result_ = Result::bad_frame;
    while (size && result_ == Result::working) {
        uint8_t byte = *bytes++;
        --size;
        if (header_position_ < header_size()) {
            if (header_position_ < crc_offset()) crc_ = crc_byte(crc_, byte);
            header_[header_position_++] = byte;
            if (header_position_ != header_size()) continue;
            if (!parse_header()) return result_ = Result::bad_frame;
        } else {
            crc_ = crc_byte(crc_, byte);
            if (unknown_version_ || bad_semantics_) ++payload_position_;
            else {
                const auto position = payload_position_;
                if (!payload_byte(byte)) {
                    bad_semantics_ = true;
                    payload_position_ = position + 1;
                }
            }
        }
        if (payload_position_ == payload_size_) {
            if ((crc_ ^ crc_xor) != load_le(header_ + crc_offset(), i32_bytes))
                return result_ = Result::bad_crc;
            if (unknown_version_) return result_ = Result::unsupported_version;
            return result_ = !bad_semantics_ && state_ == Segment::done ? Result::complete : Result::bad_payload;
        }
    }
    return result_;
}

Result Codec::begin_write(Identity identity, const Candidate& source) {
    *this = {};
    identity_ = identity;
    if (!valid_identity(identity))
        return result_ = Result::bad_frame;
    if (identity.kind == Kind::project)
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
            if (!valid_project_sequences(source, timbre)) return result_ = Result::bad_payload;
    source_ = &source;
    mode_ = Mode::measuring;
    reset_payload();
    return result_ = Result::working;
}

void Codec::make_header() {
    const bool local = identity_.frame == Frame::local;
    std::memcpy(header_, local ? local_magic : portable_magic, sizeof(local_magic));
    store_le(header_ + version_offset, i16_bytes, initial_version);
    header_[kind_offset] = static_cast<uint8_t>(identity_.kind);
    if (local) {
        store_le(header_ + slot_offset, i16_bytes, identity_.slot);
    }
    store_le(header_ + (local ? local_length_offset : portable_length_offset), i32_bytes, payload_size_);
    crc_ = crc_xor;
}

bool Codec::prepare(size_t budget) {
    if (result_ != Result::working || mode_ == Mode::reading) return false;
    while (budget && mode_ != Mode::emitting) {
        --budget;
        if (mode_ == Mode::checksumming && header_position_ < crc_offset()) {
            crc_ = crc_byte(crc_, header_[header_position_++]);
            continue;
        }
        uint8_t byte = 0;
        if (!payload_byte(byte)) {
            result_ = Result::bad_payload;
            return false;
        }
        if (mode_ == Mode::checksumming) crc_ = crc_byte(crc_, byte);
        if (state_ != Segment::done) continue;
        if (mode_ == Mode::measuring) {
            payload_size_ = payload_position_;
            size_ = header_size() + payload_size_;
            make_header();
            mode_ = Mode::checksumming;
        } else {
            store_le(header_ + crc_offset(), i32_bytes, crc_ ^ crc_xor);
            mode_ = Mode::emitting;
            header_position_ = 0;
        }
        reset_payload();
    }
    return mode_ == Mode::emitting;
}

size_t Codec::write(uint8_t* bytes, size_t capacity) {
    if (mode_ != Mode::emitting || result_ != Result::working || bytes == nullptr) return 0;
    size_t written = 0;
    while (written < capacity && header_position_ < header_size())
        bytes[written++] = header_[header_position_++];
    while (written < capacity && state_ != Segment::done) {
        if (!payload_byte(bytes[written])) {
            result_ = Result::bad_payload;
            return written;
        }
        ++written;
    }
    if (state_ == Segment::done) result_ = Result::complete;
    return written;
}

void Codec::reset_payload() {
    payload_position_ = 0;
    in_embedded_sound_ = false;
    timbre_ = 0;
    acid_slot_index_ = 0;
    acid_byte_index_ = 0;
    if (identity_.kind == Kind::acid_pattern) {
        start_segment(Segment::acid_byte, 1);
        return;
    }
    if (identity_.kind == Kind::linear_pattern) {
        start_segment(Segment::phrase_count, phrase_count_bytes);
        return;
    }
    if (identity_.kind == Kind::euclidean_pattern) {
        start_list(Part::euclidean_rhythm);
        return;
    }
    if (identity_.kind == Kind::bank_name) {
        start_segment(Segment::name, program_name_bytes);
        return;
    }
    if (identity_.kind == Kind::program) {
        field_ = &engine;
        start_segment(Segment::field_header, field_header_bytes);
    } else {
        start_list(identity_.kind == Kind::project ? Part::project_common : Part::config_common);
    }
}

void Codec::start_segment(Segment segment, uint8_t size) {
    state_ = segment;
    segment_position_ = 0;
    segment_size_ = size;
}

void Codec::start_list(Part part) {
    const auto list = [&](const auto& fields, const slate_parameter_value* in, slate_parameter_value* out) {
        fields_ = fields;
        field_count_ = sizeof(fields) / sizeof(Field);
        source_values_ = in;
        destination_values_ = out;
    };
    part_ = part;
    field_index_ = 0;
    switch (part) {
    case Part::sound: {
        const auto* binding = engine_binding(engines_[timbre_]);
        if (binding != nullptr) {
            fields_ = binding->fields;
            field_count_ = binding->field_count;
            source_values_ = source_ ? source_->sounds[timbre_].values : nullptr;
            destination_values_ = destination_ ? destination_->sounds[timbre_].values : nullptr;
        }
        break;
    }
    case Part::project_common:
        list(project_shared, source_ ? source_->project_common : nullptr,
             destination_ ? destination_->project_common : nullptr);
        break;
    case Part::project_part:
        list(project_timbre, source_ ? source_->project_part[timbre_] : nullptr,
             destination_ ? destination_->project_part[timbre_] : nullptr);
        break;
    case Part::config_common:
        list(config_shared, source_ ? source_->config_common : nullptr,
             destination_ ? destination_->config_common : nullptr);
        break;
    case Part::config_part:
        list(config_timbre, source_ ? source_->config_part[timbre_] : nullptr,
             destination_ ? destination_->config_part[timbre_] : nullptr);
        break;
    case Part::euclidean_rhythm:
        list(euclidean_rhythm, source_ ? source_->project_part[0] : nullptr,
             destination_ ? destination_->project_part[0] : nullptr);
        break;
    }
    start_segment(Segment::field_count, field_count_bytes);
}

void Codec::advance_list() {
    field_ = &fields_[field_index_];
    start_segment(Segment::field_header, field_header_bytes);
}

bool Codec::payload_byte(uint8_t& byte) {
    const auto limit = mode_ == Mode::measuring ? wire_payload_max(identity_) : payload_size_;
    if (state_ == Segment::done || payload_position_ >= limit ||
        (in_embedded_sound_ && mode_ == Mode::reading && payload_position_ >= sound_end_)) return false;
    if (pattern_kind(identity_.kind) && identity_.frame == Frame::local &&
        payload_position_ < acid_pattern_name_capacity) {
        return name_byte(source_ ? source_->pattern_name.text : nullptr,
                         destination_ ? destination_->pattern_name.text : nullptr,
                         acid_pattern_name_capacity, byte);
    }
    if (identity_.kind == Kind::acid_pattern) return pattern_payload_byte(byte);
    if (identity_.kind == Kind::bank_name) {
        if (!name_byte(source_ ? source_->name.text : nullptr, destination_ ? destination_->name.text : nullptr,
                       program_name_bytes, byte)) return false;
        if (payload_position_ == program_name_bytes) state_ = Segment::done;
        return true;
    }
    if (identity_.kind == Kind::program && payload_position_ == program_name_bytes) {
        if (source_) byte = source_->name.category;
        if (byte >= program_category_count) return false;
        if (destination_) destination_->name.category = byte;
        ++payload_position_;
        return true;
    }
    if (identity_.kind == Kind::program && payload_position_ < program_name_bytes) {
        return name_byte(source_ ? source_->name.text : nullptr,
                         destination_ ? destination_->name.text : nullptr,
                         program_name_bytes, byte);
    }
    if (source_ != nullptr) {
        if (segment_position_ == 0 && !make_segment()) return false;
        byte = segment_[segment_position_];
    } else {
        segment_[segment_position_] = byte;
    }
    ++payload_position_;
    return ++segment_position_ != segment_size_ || advance_segment();
}

bool Codec::name_byte(const char* src, char* dst, uint8_t capacity, uint8_t& byte) {
    const auto index = static_cast<uint8_t>(payload_position_);
    const char* name = src != nullptr ? src : dst;
    if (src != nullptr) byte = static_cast<uint8_t>(src[index]);
    if (!valid_name_char(index, byte) || (index != 0 && name[index - 1] == 0 && byte != 0)) return false;
    if (dst != nullptr) {
        dst[index] = static_cast<char>(byte);
        dst[capacity] = 0;
    }
    ++payload_position_;
    return true;
}

bool Codec::pattern_payload_byte(uint8_t& byte) {
    const auto name_size = identity_.frame == Frame::local ? acid_pattern_name_capacity : 0;
    const auto index = static_cast<uint16_t>(payload_position_ - name_size);
    if (source_) {
        if (index == 0 && !valid_acid_pattern(source_->pattern)) return false;
        byte = acid_pattern_byte(source_->pattern, index);
    } else {
        set_acid_pattern_byte(destination_->pattern, index, byte);
    }
    ++payload_position_;
    const uint32_t payload_end = static_cast<uint32_t>(name_size) + acid_pattern_payload_bytes;
    if (payload_position_ == payload_end) {
        if (destination_ && !valid_acid_pattern(destination_->pattern)) return false;
        state_ = Segment::done;
    }
    return true;
}

bool Codec::make_segment() {
    switch (state_) {
    case Segment::field_count:
        store_le(segment_, field_count_bytes, field_count_);
        return true;
    case Segment::field_header: {
        if (field_ == &engine) scalar_.discrete = engine_choice(source_->sounds[timbre_].engine);
        else scalar_ = source_values_[field_->index];
        if (!slate_parameter_validate(field_->parameter, scalar_)) return false;
        field_size_ = scalar_bytes;
        if (field_->codec == ScalarCodec::enum_token)
            field_size_ = slate_parameters[field_->parameter].choices[scalar_.discrete].name_size;
        else if (field_->codec == ScalarCodec::asset_ref) field_size_ = asset_ref_bytes;
        store_le(segment_, i16_bytes, field_->identity);
        segment_[field_codec_offset] = static_cast<uint8_t>(field_->codec);
        segment_[field_length_offset] = field_size_;
        return true;
    }
    case Segment::field_value:
        return encode_scalar(field_->parameter, field_->codec, scalar_, segment_) == field_size_;
    case Segment::sound_length:
        store_le(segment_, embedded_length_bytes, sound_lengths_[timbre_]);
        return true;
    case Segment::phrase_count:
        segment_[0] = source_->phrases[timbre_].length;
        return true;
    case Segment::step_kind: {
        const auto& step = source_->phrases[timbre_].steps[step_index_];
        if (!SequencerRuntime::valid_step(step)) return false;
        const auto code = step.kind == LinearStepKind::note ? StepCode::note
                        : step.kind == LinearStepKind::rest ? StepCode::rest : StepCode::tie;
        segment_[0] = pack_step_kind(static_cast<uint8_t>(code), step.condition);
        return true;
    }
    case Segment::note_values: {
        const auto& step = source_->phrases[timbre_].steps[step_index_];
        segment_[0] = static_cast<uint8_t>(step.offset);
        segment_[1] = step.velocity;
        return true;
    }
    case Segment::acid_byte: {
        const auto& pattern = source_->acid_working_patterns[timbre_][acid_slot_index_];
        if (acid_byte_index_ == 0 && !valid_acid_pattern(pattern)) return false;
        segment_[0] = acid_pattern_byte(pattern, acid_byte_index_);
        return true;
    }
    case Segment::euclidean_cell: {
        const auto condition = source_->euclidean_conditions[timbre_][cell_index_];
        const auto velocity = source_->euclidean_velocities[timbre_][cell_index_];
        if (!valid_step_condition(condition) || !valid_euclidean_step_velocity(velocity)) return false;
        segment_[0] = condition;
        segment_[1] = velocity;
        return true;
    }
    case Segment::name:
    case Segment::done: return false;
    }
    return false;
}

bool Codec::advance_segment() {
    switch (state_) {
    case Segment::field_count:
        if (load_le(segment_, field_count_bytes) != field_count_) return false;
        advance_list();
        return true;
    case Segment::field_header:
        field_size_ = segment_[field_length_offset];
        if (load_le(segment_, i16_bytes) != field_->identity ||
            segment_[field_codec_offset] != static_cast<uint8_t>(field_->codec) ||
            (field_->codec == ScalarCodec::enum_token ? field_size_ == 0 || field_size_ > value_max_bytes
                : field_size_ != (field_->codec == ScalarCodec::asset_ref ? asset_ref_bytes : scalar_bytes))) return false;
        start_segment(Segment::field_value, field_size_);
        return true;
    case Segment::field_value:
        return use_scalar();
    case Segment::sound_length:
        sound_start_ = payload_position_;
        in_embedded_sound_ = true;
        if (mode_ == Mode::reading) {
            const auto length = load_le(segment_, embedded_length_bytes);
            if (length == 0 || length > program_payload_max_bytes || length > payload_size_ - sound_start_)
                return false;
            sound_end_ = sound_start_ + length;
        }
        field_ = &engine;
        start_segment(Segment::field_header, field_header_bytes);
        return true;
    case Segment::phrase_count:
        step_count_ = segment_[0];
        if (step_count_ > linear_phrase_capacity ||
            (identity_.kind == Kind::linear_pattern && step_count_ == 0)) return false;
        if (destination_) destination_->phrases[timbre_].length = step_count_;
        step_index_ = 0;
        if (step_count_ != 0) start_segment(Segment::step_kind, phrase_count_bytes);
        else finish_phrase();
        return true;
    case Segment::step_kind:
        switch (static_cast<StepCode>(packed_step_kind(segment_[0]))) {
        case StepCode::note: step_ = {LinearStepKind::note, 0, 0}; break;
        case StepCode::rest: step_ = {LinearStepKind::rest, 0, 0}; break;
        case StepCode::tie: step_ = {LinearStepKind::tie, 0, 0}; break;
        default: return false;
        }
        step_.condition = packed_step_condition(segment_[0]);
        start_segment(Segment::note_values, note_bytes - phrase_count_bytes);
        return true;
    case Segment::euclidean_cell:
        if (!valid_step_condition(segment_[0]) || !valid_euclidean_step_velocity(segment_[1])) return false;
        if (destination_) {
            destination_->euclidean_conditions[timbre_][cell_index_] = segment_[0];
            destination_->euclidean_velocities[timbre_][cell_index_] = segment_[1];
        }
        if (++cell_index_ < euclidean_cell_count) {
            start_segment(Segment::euclidean_cell, euclidean_cell_bytes);
            return true;
        }
        cell_index_ = 0;
        return finish_euclidean_cells();
    case Segment::note_values: {
        const auto encoded = segment_[0];
        const int offset = encoded <= INT8_MAX ? encoded : int{encoded} - (UINT8_MAX + 1);
        step_.offset = static_cast<int8_t>(offset);
        step_.velocity = segment_[1];
        return finish_step();
    }
    case Segment::acid_byte: {
        AcidPatternPayload* pattern = nullptr;
        if (destination_) {
            pattern = &destination_->acid_working_patterns[timbre_][acid_slot_index_];
            set_acid_pattern_byte(*pattern, acid_byte_index_, segment_[0]);
        }
        if (++acid_byte_index_ < acid_pattern_payload_bytes) {
            start_segment(Segment::acid_byte, 1);
            return true;
        }
        if (pattern && !valid_acid_pattern(*pattern)) return false;
        acid_byte_index_ = 0;
        if (acid_slot_index_ + 1u < acid_working_slot_count) {
            ++acid_slot_index_;
            start_segment(Segment::acid_byte, 1);
            return true;
        }
        acid_slot_index_ = 0;
        break;
    }
    case Segment::name:
    case Segment::done: return false;
    }
    if (++timbre_ < timbre_count) start_segment(Segment::sound_length, embedded_length_bytes);
    else state_ = Segment::done;
    return true;
}

bool Codec::use_scalar() {
    if (mode_ == Mode::reading) {
        if (!decode_scalar(field_->parameter, field_->codec, segment_, field_size_, scalar_)) return false;
    }
    if (field_ == &engine) return use_engine(scalar_);
    if (destination_values_) destination_values_[field_->index] = scalar_;
    if (field_->parameter == SLATE_PARAMETER_FILTER_UTILITY_BASE) {
        utility_.base = scalar_.continuous;
        utility_owned_ = true;
    }
    if (field_->parameter == SLATE_PARAMETER_FILTER_UTILITY_WIDTH) utility_.width = scalar_.continuous;
    if (++field_index_ < field_count_) {
        advance_list();
        return true;
    }
    switch (part_) {
    case Part::sound: return finish_sound();
    case Part::project_common: start_segment(Segment::sound_length, embedded_length_bytes); break;
    case Part::project_part:
    case Part::euclidean_rhythm:
        cell_index_ = 0;
        start_segment(Segment::euclidean_cell, euclidean_cell_bytes);
        break;
    case Part::config_common: start_list(Part::config_part); break;
    case Part::config_part:
        if (++timbre_ == timbre_count) state_ = Segment::done;
        else start_list(Part::config_part);
        break;
    }
    return true;
}

bool Codec::finish_euclidean_cells() {
    const auto& candidate = mode_ == Mode::reading ? *destination_ : *source_;
    if (part_ == Part::euclidean_rhythm) {
        if (!valid_project_euclidean_timbre(candidate, 0)) return false;
        state_ = Segment::done;
        return true;
    }
    if (!valid_project_sequences(candidate, timbre_)) return false;
    start_segment(Segment::phrase_count, phrase_count_bytes);
    return true;
}

bool Codec::use_engine(slate_parameter_value value) {
    const auto id = selected_engine(static_cast<uint32_t>(value.discrete));
    const auto* entry = compiled_engine(id);
    if (!entry || (timbre_ != 0 && !compatible_engine_pair(engines_[0], id))) return false;
    engines_[timbre_] = id;
    utility_ = {};
    utility_owned_ = false;
    start_list(Part::sound);
    if (destination_) {
        auto& sound = destination_->sounds[timbre_];
        const auto* binding = engine_binding(id);
        if (binding == nullptr || !unbound_defaults(*entry, *binding, sound.values)) return false;
        sound.engine = id;
    }
    return true;
}

bool Codec::finish_sound() {
    if ((mode_ == Mode::reading || mode_ == Mode::measuring) && utility_owned_ &&
        !valid_utility_window(utility_)) return false;
    if (identity_.kind == Kind::program) {
        state_ = Segment::done;
        return true;
    }
    if (mode_ == Mode::reading && payload_position_ != sound_end_) return false;
    if (mode_ == Mode::measuring)
        sound_lengths_[timbre_] = static_cast<uint16_t>(payload_position_ - sound_start_);
    in_embedded_sound_ = false;
    start_list(Part::project_part);
    return true;
}

bool Codec::finish_step() {
    if (mode_ == Mode::reading && !SequencerRuntime::valid_step(step_)) return false;
    if (destination_) destination_->phrases[timbre_].steps[step_index_] = step_;
    if (++step_index_ < step_count_) start_segment(Segment::step_kind, phrase_count_bytes);
    else finish_phrase();
    return true;
}

void Codec::finish_phrase() {
    if (identity_.kind == Kind::linear_pattern) {
        state_ = Segment::done;
        return;
    }
    acid_slot_index_ = 0;
    acid_byte_index_ = 0;
    start_segment(Segment::acid_byte, 1);
}
}
