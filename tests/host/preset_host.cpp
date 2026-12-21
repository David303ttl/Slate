/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "audio_block_timing.h"
#include "block_handoff.h"
#include "envelope.h"
#include "preset_codec.h"
#include "gain_measurement.h"
#include "wavetable_assets.h"
#include <iomanip>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
extern "C" uint32_t slate_platform_time_us(void) { return 0; }

namespace {

using namespace slate;
using namespace slate::preset;
constexpr size_t chunks[] = {1, 7, 31, 512};
constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
constexpr float frames_per_second = float(SLATE_CORE_CLOCK_HZ) / SLATE_AUDIO_FRAME_CYCLES;

EngineId engine_id(const std::string& token) {
    for (uint32_t i = 0; i < slate_parameters[engine.parameter].choice_count; ++i)
        if (token == slate_parameters[engine.parameter].choices[i].name) return selected_engine(i);
    return EngineId::unbound;
}

uint16_t parameter_id(const std::string& name) {
    for (uint16_t i = 0; i < SLATE_PARAMETER_COUNT; ++i)
        if (name == slate_parameters[i].name) return i;
    std::cerr << "Unknown parameter " << name << '\n';
    std::abort();
}

slate_parameter_value* sound_value(Sound& sound, uint16_t parameter) {
    const auto* layout = generated_parameter_layout_for_engine(sound.engine);
    for (uint16_t i = 0; i < layout->count; ++i)
        if (layout->parameters[i] == &slate_parameters[parameter]) return &sound.values[i];
    return nullptr;
}

slate_parameter_value read_value(uint16_t parameter, const std::string& text) {
    slate_parameter_value value{};
    const auto& descriptor = slate_parameters[parameter];
    if (descriptor.type == SLATE_PARAMETER_CONTINUOUS) {
        const auto bits = static_cast<uint32_t>(std::stoul(text));
        std::memcpy(&value.continuous, &bits, sizeof(bits));
    } else if (descriptor.type == SLATE_PARAMETER_ENUM) {
        size_t i = 0;
        while (i < descriptor.choice_count && text != descriptor.choices[i].name) ++i;
        assert(i < descriptor.choice_count);
        value.discrete = static_cast<int32_t>(i);
    } else value.discrete = std::stoi(text);
    return value;
}

void print_value(unsigned target, const slate_parameter_descriptor& descriptor, slate_parameter_value value) {
    std::cout << "V " << target << ' ' << descriptor.name << ' ';
    if (descriptor.type == SLATE_PARAMETER_CONTINUOUS) {
        uint32_t bits;
        std::memcpy(&bits, &value.continuous, sizeof(bits));
        std::cout << bits;
    } else if (descriptor.type == SLATE_PARAMETER_ENUM) std::cout << descriptor.choices[value.discrete].name;
    else std::cout << value.discrete;
    std::cout << '\n';
}

std::string pattern_hex(const AcidPatternPayload& pattern) {
    std::string text;
    text.reserve(acid_pattern_payload_bytes * 2);
    constexpr char digits[] = "0123456789abcdef";
    for (uint16_t index = 0; index < acid_pattern_payload_bytes; ++index) {
        const auto byte = acid_pattern_byte(pattern, index);
        text.push_back(digits[byte >> 4]);
        text.push_back(digits[byte & 0x0f]);
    }
    return text;
}

void read_pattern_hex(const std::string& text, AcidPatternPayload& pattern) {
    assert(text.size() == acid_pattern_payload_bytes * 2);
    for (uint16_t index = 0; index < acid_pattern_payload_bytes; ++index)
        set_acid_pattern_byte(pattern, index,
            static_cast<uint8_t>(std::stoul(text.substr(index * 2, 2), nullptr, 16)));
}

// Directory of Wnnn.BIN files for Program playback, given by --waves.
std::filesystem::path playback_waves;

// The banks one sound references, resolved as recall does: WT needs each file, FM keeps an operator without one silent.
class ResidentSound {
public:
    ResidentSound(const Sound& sound, const std::filesystem::path& directory) {
        const auto& fields = engine_bank_fields(sound.engine);
        for (uint8_t slot = 0; slot < fields.count; ++slot) {
            if (!bank_referenced(fields, slot, sound.values)) continue;
            auto& bank = set.banks[slot];
            const auto number = static_cast<uint8_t>(sound.values[fields.values[slot]].discrete);
            const auto path = directory / file_name(number);
            if (!fields.required && !std::filesystem::is_regular_file(path)) {
                bank.number = number;
                bank.resolved = true;
            } else {
                bank = load(path, number, static_cast<uint8_t>(sound.values[fields.frames[slot]].discrete), pcm_[slot]);
            }
        }
    }
    ResidentSound(const ResidentSound&) = delete;
    ResidentSound& operator=(const ResidentSound&) = delete;

    static std::string file_name(unsigned number) {
        auto digits = std::to_string(number);
        digits.insert(0, wave_file_digits - digits.size(), '0');
        return wave_file_prefix + digits + ".BIN";
    }
    WavetableSet set{};

private:
    std::vector<uint8_t> pcm_[maximum_engine_banks];

    static WavetableBank load(const std::filesystem::path& path, uint8_t number, uint8_t frame,
                              std::vector<uint8_t>& pcm) {
        std::ifstream input(path, std::ios::binary);
        assert(input);
        const std::vector<uint8_t> file((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        const auto size = static_cast<uint32_t>(file.size());
        WavetableBankMetadata metadata{};
        assert(parse_wavetable_bank_header(file.data(), size, size, number, metadata));
        pcm.resize(wavetable_format::morph_pcm_max_bytes);
        WavetableBankDecoder decoder;
        assert(decoder.begin(metadata, frame, pcm.data(), static_cast<uint32_t>(pcm.size())));
        const auto blocks = [&](uint32_t offset, uint32_t bytes, auto feed) {
            for (uint32_t done = 0; done < bytes; done += sha256_block_bytes)
                assert(feed(file.data() + offset + done, std::min<uint32_t>(sha256_block_bytes, bytes - done)));
        };
        blocks(decoder.directory_offset(), decoder.directory_bytes(),
               [&](const uint8_t* bytes, uint32_t count) { return decoder.feed_directory(bytes, count); });
        assert(decoder.finish_directory());
        blocks(decoder.pcm_offset(), decoder.pcm_bytes(),
               [&](const uint8_t* bytes, uint32_t count) { return decoder.feed_pcm(bytes, count); });
        WavetableBank bank{};
        assert(decoder.finish(bank));
        return bank;
    }
};

constexpr float nominal_hold_seconds = 0.38f;
struct Audition {
    std::ostream* samples;
    float hold_seconds;
    bool move_wheel;
    float peak = 0;
};

uint32_t render(Sound& sound, unsigned target, unsigned key, unsigned velocity, bool authored,
                const std::filesystem::path& waves = playback_waves, Audition* audition = nullptr) {
    SynthesisKernel kernel{};
    ControlPublication controls{};
    BlockHandoff handoff{};
    MidiService midi{};
    slate_midi_capture_init();
    initialize_midi(midi);
    kernel.initialize();
    controls.initialize();
    handoff.initialize();
    const auto* entry = compiled_engine(sound.engine);
    assert(kernel.request_binding(target, sound.engine) == CoreStatus::applied);
    const ResidentSound resident(sound, waves);
    assert(controls.stage(target, *entry, sound.values, entry->parameter_layout->count, nullptr, nullptr, 0,
                          &resident.set) == ControlStageStatus::staged);
    uint32_t now_us = 1000;
    uint32_t peak = 0;
    const auto block = [&] {
        slate_audio_frame output[frames];
        handoff.render(midi, kernel, controls, output, frames, now_us);
        now_us += audio_block_duration_us(frames);
        uint32_t level = 0;
        float samples[frames];
        for (unsigned index = 0; index < frames; ++index) {
            const auto frame = output[index];
            assert(frame.left == frame.right);
            if (audition) {
                samples[index] = (static_cast<int32_t>(frame.left) - static_cast<int32_t>(SLATE_AUDIO_SILENCE)) /
                                 static_cast<float>(output_positive_code_span);
                audition->peak = std::max(audition->peak, std::fabs(samples[index]));
            }
            const auto distance = frame.left > SLATE_AUDIO_SILENCE ? frame.left - SLATE_AUDIO_SILENCE
                                                                  : SLATE_AUDIO_SILENCE - frame.left;
            level = std::max(level, distance);
        }
        if (audition && audition->samples != nullptr)
            audition->samples->write(reinterpret_cast<const char*>(samples), sizeof(samples));
        return level;
    };
    const auto send = [&](uint8_t status, unsigned data, unsigned strength) {
        const uint8_t packet[] = {static_cast<uint8_t>(status >> 4),
                                   static_cast<uint8_t>(status | handoff.receive_channel(target)),
                                   static_cast<uint8_t>(data), static_cast<uint8_t>(strength)};
        slate_midi_capture_usb(packet, 1, now_us);
        for (unsigned port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) service_midi(midi, now_us);
    };
    assert(block() == 0);
    const auto& active = *controls.active(target);
    assert(active.generation != 0);
    assert(std::memcmp(active.values, sound.values, entry->parameter_layout->count * sizeof(sound.values[0])) == 0);
    send(0x90, key, velocity);
    test::GainReading gains[static_cast<size_t>(test::GainStage::count)]{};
    if (authored) test::gain_readings = gains;
    const auto hold_seconds = audition ? audition->hold_seconds : nominal_hold_seconds;
    const auto hold_blocks = static_cast<unsigned>(hold_seconds * frames_per_second / frames);
    for (unsigned i = 0; i < hold_blocks; ++i) {
        if (audition && audition->move_wheel && i == hold_blocks / 2)
            send(0xb0, SLATE_MIDI_CC_MOD_WHEEL, 110);
        peak = std::max(peak, block());
    }
    test::gain_readings = nullptr;
    // Preset verdicts print as F lines for the current case; the oracle collects them across a run.
    if (!handoff.gate_open(target)) std::cout << "F note ended during the " << hold_seconds << " s hold\n";
    send(0x80, key, 0);
    auto authored_release = sound_value(sound, SLATE_PARAMETER_ENV_FILTER_RELEASE_DURATION)->continuous;
    if (const auto* amp = sound_value(sound, SLATE_PARAMETER_ENV_AMP_RELEASE_DURATION))
        authored_release = std::max(authored_release, amp->continuous);
    if (sound.engine == EngineId::kick) {
        const auto seconds = [&](uint32_t id) { return sound_value(sound, id)->continuous; };
        const float sub = seconds(SLATE_PARAMETER_ENGINE_KICK_BODY_ATTACK) +
                          seconds(SLATE_PARAMETER_ENGINE_KICK_BODY_HOLD) + seconds(SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY);
        const float punch = seconds(SLATE_PARAMETER_ENGINE_KICK_PUNCH_ATTACK) +
                            seconds(SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY);
        authored_release = std::max(authored_release, std::max(sub, punch) - hold_seconds);
    }
    // FM operator releases stretch by 2^(-key rate x octaves above C4), latched at the note.
    constexpr uint16_t operator_releases[]{SLATE_PARAMETER_ENGINE_FM_OP1_ENV_RELEASE_TIME,
        SLATE_PARAMETER_ENGINE_FM_OP2_ENV_RELEASE_TIME, SLATE_PARAMETER_ENGINE_FM_OP3_ENV_RELEASE_TIME,
        SLATE_PARAMETER_ENGINE_FM_OP4_ENV_RELEASE_TIME};
    constexpr uint16_t operator_key_rates[]{SLATE_PARAMETER_ENGINE_FM_OP1_KEY_RATE,
        SLATE_PARAMETER_ENGINE_FM_OP2_KEY_RATE, SLATE_PARAMETER_ENGINE_FM_OP3_KEY_RATE,
        SLATE_PARAMETER_ENGINE_FM_OP4_KEY_RATE};
    constexpr float reference_key = 60, semitones_per_octave = 12;
    for (unsigned op = 0; op < std::size(operator_releases); ++op) {
        const auto* release = sound_value(sound, operator_releases[op]);
        if (release == nullptr) continue;
        const auto octaves = (static_cast<float>(key) - reference_key) / semitones_per_octave;
        authored_release = std::max(authored_release, release->continuous *
            std::exp2(-sound_value(sound, operator_key_rates[op])->continuous * octaves));
    }
    constexpr float settle_seconds = 0.15f;
    const auto release_blocks = static_cast<unsigned>(std::ceil((authored_release + settle_seconds) *
                                                                frames_per_second / frames));
    unsigned last_audible_block = 0;
    uint32_t tail = 0;
    for (unsigned i = 0; i < release_blocks; ++i) {
        tail = block();
        if (tail != 0) last_audible_block = i + 1;
    }
    const auto safety = handoff.output_safety_counters();
    if (tail != 0 || handoff.gate_open(target) || kernel.member_count(target) != 0)
        std::cout << "F key " << key << " still sounding " << release_blocks * frames / frames_per_second
                  << " s after note-off\n";
    if (safety.clipped_samples != 0 || safety.non_finite_samples != 0 || safety.conversion_saturations != 0)
        std::cout << "F key " << key << " output safety: " << safety.clipped_samples << " clipped, "
                  << safety.non_finite_samples << " non-finite, " << safety.conversion_saturations << " saturated\n";
    constexpr uint32_t audible_peak = (SLATE_AUDIO_CODE_MAX + 1) / 1000;
    if (!authored) return peak;
    if (peak < audible_peak)
        std::cout << "F silent during the " << hold_seconds << " s hold: peak "
                  << 20 * std::log10(static_cast<float>(std::max(peak, 1u)) / output_positive_code_span) << " dBFS\n";
    std::cout << "A " << peak << ' ' << last_audible_block << ' ' << release_blocks << '\n';
    const auto timbre_stage = target == 0 ? test::GainStage::timbre_a : test::GainStage::timbre_b;
    std::cout << "G";
    for (auto stage : {test::GainStage::source, test::GainStage::filter, test::GainStage::amplifier,
                       timbre_stage, test::GainStage::pre_safety}) {
        const auto& reading = gains[static_cast<size_t>(stage)];
        assert(reading.samples != 0);
        std::cout << ' ' << reading.peak << ' ' << std::sqrt(reading.squares / reading.samples);
    }
    std::cout << '\n';
    return peak;
}

void dump(Candidate& candidate, Kind kind) {
    if (kind == Kind::program || kind == Kind::project) {
        const uint8_t count = kind == Kind::program ? 1 : timbre_count;
        for (uint8_t target = 0; target < count; ++target) {
            const auto& sound = candidate.sounds[target];
            std::cout << "E " << unsigned(target) << ' '
                      << slate_parameters[engine.parameter].choices[engine_choice(sound.engine)].name << '\n';
            const auto* layout = generated_parameter_layout_for_engine(sound.engine);
            for (uint16_t i = 0; i < layout->count; ++i)
                if (layout->parameters[i]->persisted) print_value(target, *layout->parameters[i], sound.values[i]);
        }
    }
    if (kind == Kind::acid_pattern) {
        std::cout << "N " << candidate.pattern_name.text << '\n';
        std::cout << "P " << pattern_hex(candidate.pattern) << '\n';
    }
    if (kind == Kind::linear_pattern || kind == Kind::euclidean_pattern)
        std::cout << "N " << candidate.pattern_name.text << '\n';
    if (kind == Kind::bank_name) std::cout << "N " << candidate.name.text << '\n';
    for (uint8_t target = 0; target <= shared_target; ++target) {
        for (uint16_t parameter = 0; parameter < SLATE_PARAMETER_COUNT; ++parameter)
            if (const auto* value = setting(candidate, kind, parameter, target))
                print_value(target, slate_parameters[parameter], *value);
        const bool phrase_target = kind == Kind::linear_pattern ? target == 0 :
            kind == Kind::project && target != shared_target;
        if (kind == Kind::euclidean_pattern ? target == 0 : phrase_target && kind == Kind::project) {
            std::cout << "K " << unsigned(target);
            for (const auto condition : candidate.euclidean_conditions[target]) std::cout << ' ' << unsigned(condition);
            std::cout << "\nU " << unsigned(target);
            for (const auto velocity : candidate.euclidean_velocities[target].value) std::cout << ' ' << unsigned(velocity);
            std::cout << '\n';
        }
        if (!phrase_target) continue;
        const auto& phrase = candidate.phrases[target];
        std::cout << "L " << unsigned(target) << ' ' << unsigned(phrase.length) << '\n';
        for (uint8_t i = 0; i < phrase.length; ++i) {
            const auto& step = phrase.steps[i];
            const auto* token = slate_parameters[SLATE_PARAMETER_LINEAR_STEP_KIND].choices[unsigned(step.kind)].name;
            std::cout << "S " << unsigned(target) << ' ' << token << ' '
                      << int(step.offset) << ' ' << unsigned(step.velocity) << ' ' << unsigned(step.condition) << '\n';
        }
        if (kind != Kind::project) continue;
        for (uint8_t slot = 0; slot < acid_working_slot_count; ++slot)
            std::cout << "Q " << unsigned(target) << ' ' << unsigned(slot) << ' '
                      << pattern_hex(candidate.acid_working_patterns[target][slot]) << '\n';
    }
}

void write_record(const std::string& path, Identity identity, Candidate& candidate) {
    std::string a, b;
    unsigned edit_count, lengths[timbre_count];
    std::cin >> a >> b >> edit_count >> lengths[0] >> lengths[1];
    assert(initialize_candidate(candidate, identity.kind, engine_id(a), engine_id(b)));
    std::string label;
    unsigned category{};
    std::cin >> std::quoted(label) >> category;
    candidate.name.category = static_cast<uint8_t>(category);
    if (pattern_kind(identity.kind)) {
        assert(label.size() <= acid_pattern_name_capacity);
        std::fill_n(candidate.pattern_name.text, sizeof(candidate.pattern_name.text), 0);
        std::copy(label.begin(), label.end(), candidate.pattern_name.text);
    } else {
        assert(label.size() <= program_name_bytes);
        std::fill_n(candidate.name.text, sizeof(candidate.name.text), 0);
        std::copy(label.begin(), label.end(), candidate.name.text);
    }
    for (unsigned i = 0; i < edit_count; ++i) {
        unsigned target;
        std::string name, text;
        std::cin >> target >> name >> text;
        const auto parameter = parameter_id(name);
        auto* value = setting(candidate, identity.kind, parameter, target);
        if (value == nullptr && target < timbre_count) value = sound_value(candidate.sounds[target], parameter);
        assert(value != nullptr);
        *value = read_value(parameter, text);
    }
    const uint8_t condition_targets = identity.kind == Kind::project ? timbre_count :
        identity.kind == Kind::euclidean_pattern ? 1 : 0;
    for (uint8_t target = 0; target < condition_targets; ++target) {
        for (uint8_t step = 0; step < euclidean_cell_count; ++step) {
            unsigned code;
            std::cin >> code;
            candidate.euclidean_conditions[target][step] = static_cast<uint8_t>(code);
        }
        for (uint8_t step = 0; step < euclidean_cell_count; ++step) {
            unsigned velocity;
            std::cin >> velocity;
            candidate.euclidean_velocities[target][step] = static_cast<uint8_t>(velocity);
        }
    }
    const uint8_t phrase_targets = identity.kind == Kind::project ? timbre_count :
        identity.kind == Kind::linear_pattern ? 1 : 0;
    for (uint8_t target = 0; target < phrase_targets; ++target) {
        assert(lengths[target] <= linear_phrase_capacity);
        auto& phrase = candidate.phrases[target];
        phrase.length = static_cast<uint8_t>(lengths[target]);
        for (uint8_t i = 0; i < phrase.length; ++i) {
            std::string token;
            int offset, velocity;
            unsigned condition;
            std::cin >> token >> offset >> velocity >> condition;
            const auto kind = read_value(SLATE_PARAMETER_LINEAR_STEP_KIND, token).discrete;
            phrase.steps[i] = {static_cast<LinearStepKind>(kind), static_cast<int8_t>(offset),
                               static_cast<uint8_t>(velocity), static_cast<uint8_t>(condition)};
        }
    }
    if (identity.kind == Kind::project) {
        for (uint8_t target = 0; target < timbre_count; ++target) {
            for (uint8_t slot = 0; slot < acid_working_slot_count; ++slot) {
                std::string encoded;
                std::cin >> encoded;
                read_pattern_hex(encoded, candidate.acid_working_patterns[target][slot]);
            }
        }
    } else if (identity.kind == Kind::acid_pattern) {
        std::string encoded;
        std::cin >> encoded;
        read_pattern_hex(encoded, candidate.pattern);
    }
    Codec codec{};
    assert(codec.begin_write(identity, candidate) == Result::working);
    const auto chunk = chunks[identity.slot % std::size(chunks)];
    assert(codec.write(nullptr, 0) == 0 && !codec.prepare(0));
    for (size_t i = 0; codec.result() == Result::working && !codec.prepare(chunk); ++i)
        assert(i < project_local_max_bytes * 2);
    assert(codec.result() == Result::working);
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    assert(output);
    uint8_t bytes[chunks[std::size(chunks) - 1]];
    for (size_t i = 0; codec.result() == Result::working; ++i) {
        const auto count = codec.write(bytes, chunk);
        assert(count && i < codec.encoded_size());
        output.write(reinterpret_cast<const char*>(bytes), count);
    }
    assert(output && codec.result() == Result::complete && static_cast<size_t>(output.tellp()) == codec.encoded_size());
}

void read_record(const std::string& path, Identity identity, Candidate& candidate, char command) {
    unsigned expected, velocity, target;
    int key;
    std::cin >> expected >> key >> velocity >> target;
    std::ifstream file(path, std::ios::binary);
    assert(file);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
    for (const auto chunk : chunks) {
        Codec codec{};
        auto result = codec.begin_read(identity, bytes.size(), candidate);
        for (size_t i = 0; i < bytes.size() && result == Result::working; i += chunk)
            result = codec.read(bytes.data() + i, std::min(chunk, bytes.size() - i));
        if (unsigned(result) != expected) {
            std::cerr << path << " expected " << expected << " observed " << unsigned(result) << '\n';
            std::abort();
        }
    }
    if (expected == unsigned(Result::complete)) {
        dump(candidate, identity.kind);
        if (key >= 0) {
            auto& sound = candidate.sounds[0];
            const auto authored_peak = render(sound, target, key, velocity, true);
            const int octave = 12;
            const unsigned maximum_velocity = 127;
            const auto lower = render(sound, target, std::max(0, key - octave), maximum_velocity, false);
            const auto upper = render(sound, target, std::min(127, key + octave), maximum_velocity, false);
            const auto register_peak = std::max({authored_peak, lower, upper});
            // Held octave notes at maximum velocity stay below the AMP saturation ceiling.
            constexpr float register_peak_limit = amplifier_saturation_ceiling;
            std::cout << "H " << register_peak << ' '
                      << static_cast<unsigned>(register_peak_limit * output_positive_code_span) << '\n';
            if (command == 'P' || command == 'Q') {
                float audition_peak = 0;
                for (bool held : {false, true}) {
                    std::ofstream output;
                    if (command == 'P') {
                        output.open(path + (held ? ".held.f32" : ".short.f32"), std::ios::binary);
                        assert(output);
                    }
                    Audition take{command == 'P' ? &output : nullptr, held ? 1.8f : 0.09f, held};
                    render(sound, target, held ? 60 : 48, held ? 110 : 72, false, playback_waves, &take);
                    if (command == 'P') assert(output);
                    audition_peak = std::max(audition_peak, take.peak);
                }
                const auto precision = std::cout.precision();
                std::cout << "Q " << std::setprecision(std::numeric_limits<float>::max_digits10)
                          << audition_peak << '\n';
                std::cout.precision(precision);
            }
        }
    }
}

}

int main(int argc, const char* argv[]) {
    if (argc == 3 && std::strcmp(argv[1], "--waves") == 0) {
        playback_waves = argv[2];
        assert(std::filesystem::is_directory(playback_waves));
    } else {
        assert(argc == 1);
    }
    std::cout << "M " << sizeof(Candidate) << ' ' << sizeof(Codec) << '\n';
    std::cout << "B " << sub_payload_max_bytes << ' ' << acid_payload_max_bytes << ' ' << wavetable_payload_max_bytes << ' '
              << fm_payload_max_bytes << ' ' << kick_payload_max_bytes << ' '
              << program_local_max_bytes << ' ' << program_portable_max_bytes << ' '
              << project_local_max_bytes << ' '
              << config_local_max_bytes << ' ' << acid_pattern_local_max_bytes << ' '
              << acid_pattern_portable_max_bytes << ' ' << linear_pattern_local_max_bytes << ' '
              << euclidean_pattern_local_max_bytes << ' '
              << linear_pattern_portable_max_bytes << ' ' << euclidean_pattern_portable_max_bytes << '\n';
    char command;
    std::string path;
    unsigned kind, portable, slot;
    Candidate candidate{};
    while (std::cin >> command >> path >> kind >> portable >> slot) {
        candidate = {};
        const Identity identity{static_cast<Kind>(kind), portable ? Frame::portable : Frame::local,
                                static_cast<uint16_t>(slot)};
        std::cout << "C " << path << '\n';
        if (command == 'W') write_record(path, identity, candidate);
        else {
            assert(command == 'R' || command == 'P' || command == 'Q');
            read_record(path, identity, candidate, command);
        }
    }
    assert(std::cin.eof());
}
