/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "diagnostic_midi.h"
#include "elapsed_time.h"
#include "midi_transmit.h"
#include "byte_order.h"
#include "sysex_wire.h"
#include <limits.h>
#if defined(SLATE_TIMING)
#include "timing_scopes.h"
#include <cstring>
namespace slate {
namespace {
using namespace slate::diagnostic_format;
constexpr uint32_t snapshot_bytes = sizeof(uint32_t) * slate::diagnostic_snapshot_words;
constexpr uint32_t phase_snapshot_bytes = sizeof(uint32_t) * slate::diagnostic_phase_snapshot_words;
static_assert(payload_offset + snapshot_bytes + (snapshot_bytes + pack_group_bytes - 1) / pack_group_bytes + trailer_bytes <= slate::midi_sysex_wire_limit_bytes, "diagnostic snapshot reply bound");
static_assert(payload_offset + phase_snapshot_bytes + (phase_snapshot_bytes + pack_group_bytes - 1) / pack_group_bytes + trailer_bytes <= slate::midi_sysex_wire_limit_bytes, "diagnostic phase snapshot reply bound");
static_assert(crc_polynomial == sysex_crc_polynomial && crc_initial == sysex_crc_initial);
static_assert(pack_group_bytes == sysex_wire::group_bytes && crc_parts == sysex_wire::crc_parts &&
              trailer_bytes == sysex_wire::trailer_bytes, "diagnostic SysEx uses the shared data encoding");
bool read_only(DiagnosticOperation operation) {
    return operation == DiagnosticOperation::snapshot || operation == DiagnosticOperation::phase_snapshot ||
        operation == DiagnosticOperation::workload_status || operation == DiagnosticOperation::parameter_read ||
        operation == DiagnosticOperation::midi_edit_status || operation == DiagnosticOperation::usb_timing ||
        operation == DiagnosticOperation::msc_status ||
        diagnostic_program_operation(operation);
}
bool parameter_operation(DiagnosticOperation operation) {
    return operation == DiagnosticOperation::parameter_read || operation == DiagnosticOperation::parameter_write;
}
bool msc_operation(DiagnosticOperation operation) {
    return operation >= DiagnosticOperation::msc_status && operation <= DiagnosticOperation::preset_capture_b;
}
}

struct DiagnosticMidiAccess {
    static uint8_t payload_byte(const DiagnosticMidi& service, uint32_t offset) {
        return static_cast<uint8_t>(service.snapshot_.words[offset / sizeof(uint32_t)] >>
                                    ((offset % sizeof(uint32_t)) * CHAR_BIT));
    }

    static void append(DiagnosticMidi& service, uint8_t byte) {
        service.wire_[service.length_++] = byte;
        service.crc_ = sysex_crc_update(service.crc_, byte);
    }

    static bool begin_reply(DiagnosticMidi& service, const RuntimeStatus& readings, uint32_t now_us) {
        const bool profile = diagnostic_profile_operation(service.operation_);
        const uint32_t words = msc_operation(service.operation_) ? diagnostic_msc_words :
            parameter_operation(service.operation_) ? diagnostic_parameter_words :
            service.operation_ == DiagnosticOperation::output_tone ? diagnostic_tone_words :
            diagnostic_program_operation(service.operation_) ? diagnostic_program_header_words +
                service.snapshot_.words[static_cast<uint32_t>(DiagnosticProgramField::value_count)] :
            profile ? capture_profile(service.snapshot_, service.operation_,
            service.profile_epoch_, service.profile_groups_, service.page_) :
            capture_diagnostics(service.snapshot_, readings, now_us, service.operation_,
                                diagnostic_next_pause_transaction(service));
        if (words == 0) { service.transfer_ = DiagnosticTransfer::idle; return false; }
        service.payload_bytes_ = static_cast<uint16_t>(words * word_bytes);
        service.length_ = 0;
        service.raw_offset_ = 0;
        service.crc_ = crc_initial;
        service.wire_[service.length_++] = SLATE_MIDI_SYSEX_START;
        service.wire_[service.length_++] = prototype_manufacturer;
        uint8_t header[payload_offset - model_offset] = {model, device, major, minor, command | reply_bit};
        sysex_wire::store_word14(header + (transaction_offset - model_offset), service.transaction_);
        sysex_wire::store_word14(header + (length_offset - model_offset), service.payload_bytes_);
        for (uint8_t byte : header) append(service, byte);
        service.started_us_ = now_us;
        service.transfer_ = DiagnosticTransfer::encoding;
        return true;
    }

    static void service_reply(DiagnosticMidi& service, MidiService& midi, MidiTransmit& tx, uint32_t now_us) {
        if (service.transfer_ == DiagnosticTransfer::idle) return;
        if (service.transfer_ == DiagnosticTransfer::draining) {
            if (!tx.replying()) service.transfer_ = DiagnosticTransfer::idle;
            return;
        }
        if (!midi_capture_generation_current(midi, service.port_, service.generation_) ||
            (service.transfer_ != DiagnosticTransfer::requested &&
             elapsed(now_us, service.started_us_, transfer_timeout_us))) {
            service.transfer_ = DiagnosticTransfer::idle;
            return;
        }
        if (service.transfer_ == DiagnosticTransfer::requested) return;
        if (service.transfer_ == DiagnosticTransfer::encoding) {
            uint32_t count = service.payload_bytes_ - service.raw_offset_;
            if (count > pack_group_bytes) count = pack_group_bytes;
            uint8_t raw[pack_group_bytes], packed[pack_group_bytes + 1];
            for (uint32_t byte = 0; byte < count; ++byte) raw[byte] = payload_byte(service, service.raw_offset_ + byte);
            const auto written = sysex_wire::pack_group(raw, count, packed);
            for (uint32_t byte = 0; byte < written; ++byte) append(service, packed[byte]);
            service.raw_offset_ += count;
            if (service.raw_offset_ == service.payload_bytes_) {
                sysex_wire::store_crc(service.wire_ + service.length_, service.crc_);
                service.length_ += crc_parts;
                service.wire_[service.length_++] = SLATE_MIDI_SYSEX_END;
                service.transfer_ = DiagnosticTransfer::sending;
            }
            return;
        }

        if (tx.submit(service.port_, SLATE_MIDI_USB_CABLE_MUSICAL, service.generation_, 0, now_us, service.wire_, service.length_))
            service.transfer_ = DiagnosticTransfer::draining;
    }
};

void reset_diagnostic_midi(DiagnosticMidi& service) { service = {}; }

void accept_diagnostic_request(void* context, slate_midi_port port, uint32_t generation,
                               const uint8_t* bytes, uint32_t count) {
    if (context == nullptr || bytes == nullptr) return;
    auto& service = *static_cast<DiagnosticMidi*>(context);
    if ((port != SLATE_MIDI_USB && port != SLATE_MIDI_DIN) ||
        (count != request_bytes && count != profile_request_bytes &&
        count != parameter_request_bytes && count != msc_request_bytes && count != program_request_bytes) ||
        service.transfer_ != DiagnosticTransfer::idle) return;
    const uint8_t identity[] = {SLATE_MIDI_SYSEX_START, prototype_manufacturer, model, device, major, minor, command};
    for (uint32_t index = 0; index < sizeof(identity); ++index) if (bytes[index] != identity[index]) return;
    const bool profile = count == profile_request_bytes;
    const bool parameter = count == parameter_request_bytes;
    const bool msc_request = count == msc_request_bytes;
    const bool program = count == program_request_bytes;
    const uint32_t payload_bytes = parameter ? parameter_request_payload_bytes :
        profile ? profile_request_payload_bytes : msc_request ? msc_request_payload_bytes :
        program ? program_request_payload_bytes : 1;
    if (bytes[count - 1] != SLATE_MIDI_SYSEX_END || bytes[sequence_offset] != 0 || bytes[sequence_offset + 1] != 0 ||
        bytes[length_offset] != payload_bytes || bytes[length_offset + 1] != 0) return;
    uint16_t crc = crc_initial;
    for (uint32_t index = model_offset; index < count - trailer_bytes; ++index) {
        if (bytes[index] > SLATE_MIDI_DATA_MASK) return;
        crc = sysex_crc_update(crc, bytes[index]);
    }
    if (!sysex_wire::crc_matches(bytes + count - trailer_bytes, crc)) return;
    const uint16_t transaction = sysex_wire::load_word14(bytes + transaction_offset);
    static_assert(profile_request_payload_bytes <= parameter_request_payload_bytes, "bounded diagnostic request storage");
    static_assert(msc_request_payload_bytes <= parameter_request_payload_bytes, "bounded MSC request storage");
    uint8_t payload[parameter_request_payload_bytes]{};
    uint32_t cursor = payload_offset;
    for (uint32_t origin = 0; origin < payload_bytes; origin += pack_group_bytes) {
        const uint32_t remaining = payload_bytes - origin;
        const uint32_t group = remaining < pack_group_bytes ? remaining : pack_group_bytes;
        if (!sysex_wire::unpack_group(bytes + cursor, group, payload + origin)) return;
        cursor += group + 1;
    }
    const auto operation = static_cast<DiagnosticOperation>(payload[0]);
    if (profile ? !diagnostic_profile_operation(operation) :
        (operation > DiagnosticOperation::output_tone || diagnostic_profile_operation(operation))) return;
    if (parameter != (parameter_operation(operation) || operation == DiagnosticOperation::output_tone) ||
        msc_request != (msc_operation(operation) && operation != DiagnosticOperation::msc_status) ||
        program != diagnostic_program_operation(operation)) return;
    if ((profile || parameter || msc_operation(operation)) && port != SLATE_MIDI_USB) return;
    if (parameter) {
        const auto target = payload[parameter_timbre_offset];
        const auto index = le32(payload + parameter_parameter_offset);
        const auto value = le32(payload + parameter_value_offset);
        service.parameter_request_ = {target, index, value};
    }
    if (port == SLATE_MIDI_DIN && (!read_only(operation) || operation == DiagnosticOperation::midi_edit_status ||
                                 operation == DiagnosticOperation::usb_timing)) return;
    if (!profile && port == SLATE_MIDI_USB && operation != DiagnosticOperation::phase_snapshot &&
        service.pause_generation_ != generation) service.pause_transaction_valid_ = false;
    if (!profile && !read_only(operation)) {
        if (service.pause_transaction_valid_ && transaction <= service.pause_transaction_) return;
        service.pause_transaction_ = transaction;
        service.pause_generation_ = generation;
        service.pause_transaction_valid_ = true;
    }
    service.transaction_ = transaction;
    service.generation_ = generation;
    service.port_ = port;
    service.operation_ = operation;
    if (msc_request)
        service.msc_request_ = {le32(payload + msc_lba_offset), le32(payload + msc_count_offset)};
    if (profile) {
        service.profile_epoch_ = le32(payload + profile_request_epoch_offset);
        service.profile_groups_ = payload[profile_request_groups_offset];
        service.page_ = payload[profile_request_page_offset];
    }
    if (program) service.page_ = payload[1];
    service.transfer_ = DiagnosticTransfer::requested;
}

bool begin_diagnostic_reply(DiagnosticMidi& service, const RuntimeStatus& readings, uint32_t now_us,
                            DiagnosticOperation& accepted_operation) {
    if (service.transfer_ != DiagnosticTransfer::requested) return false;
    accepted_operation = service.operation_;
    return DiagnosticMidiAccess::begin_reply(service, readings, now_us);
}

void service_diagnostic_reply(DiagnosticMidi& service, MidiService& midi, MidiTransmit& tx, uint32_t now_us) {
    DiagnosticMidiAccess::service_reply(service, midi, tx, now_us);
}

DiagnosticTransfer diagnostic_transfer(const DiagnosticMidi& service) { return service.transfer_; }
uint16_t diagnostic_next_pause_transaction(const DiagnosticMidi& service) {
    return service.pause_transaction_valid_ ? static_cast<uint16_t>(service.pause_transaction_ + 1) : 0;
}
bool diagnostic_reply_needs_status(const DiagnosticMidi& service) {
    return !diagnostic_profile_operation(service.operation_) && !parameter_operation(service.operation_) &&
        !msc_operation(service.operation_) &&
        !diagnostic_program_operation(service.operation_) &&
        service.operation_ != DiagnosticOperation::output_tone &&
        service.operation_ != DiagnosticOperation::workload_status &&
        service.operation_ != DiagnosticOperation::midi_edit_status && service.operation_ != DiagnosticOperation::usb_timing;
}
DiagnosticOperation requested_diagnostic_operation(const DiagnosticMidi& service) {
    return service.operation_;
}
DiagnosticParameterRequest requested_diagnostic_parameter(const DiagnosticMidi& service) {
    return service.parameter_request_;
}
void set_diagnostic_parameter_reply(DiagnosticMidi& service, const DiagnosticParameterReply& reply) {
    for (uint32_t word = 0; word < diagnostic_parameter_words; ++word) service.snapshot_.words[word] = reply.words[word];
}
void set_diagnostic_tone_reply(DiagnosticMidi& service, bool accepted, float left, float right) {
    const auto word = [&](DiagnosticToneField field) -> uint32_t& {
        return service.snapshot_.words[static_cast<uint32_t>(field)];
    };
    word(DiagnosticToneField::tag) = diagnostic_format::tone_tag;
    word(DiagnosticToneField::accepted) = accepted;
    std::memcpy(&word(DiagnosticToneField::left_peak_bits), &left, sizeof(left));
    std::memcpy(&word(DiagnosticToneField::right_peak_bits), &right, sizeof(right));
}
DiagnosticMscRequest requested_diagnostic_msc(const DiagnosticMidi& service) { return service.msc_request_; }
void set_diagnostic_msc_reply(DiagnosticMidi& service, DiagnosticMscField field, uint32_t word) {
    static_assert(diagnostic_msc_words <= diagnostic_snapshot_words, "MSC reply storage");
    service.snapshot_.words[static_cast<uint32_t>(field)] = word;
}
uint8_t requested_diagnostic_program_page(const DiagnosticMidi& service) { return service.page_; }

void set_diagnostic_program_state(DiagnosticMidi& service, const uint32_t* header,
                                  const slate_parameter_value* values, uint16_t count) {
    static_assert(sizeof(slate_parameter_value) == word_bytes);
    static_assert(diagnostic_program_header_words + program_values_per_page <= diagnostic_snapshot_words);
    std::memcpy(service.snapshot_.words, header, diagnostic_program_header_words * word_bytes);
    if (count != 0)
        std::memcpy(service.snapshot_.words + diagnostic_program_header_words, values, count * word_bytes);
}
}
#endif
