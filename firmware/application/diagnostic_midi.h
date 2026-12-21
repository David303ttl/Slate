/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DIAGNOSTIC_MIDI_H
#define SLATE_DIAGNOSTIC_MIDI_H
#if defined(SLATE_TIMING)
#include "diagnostic_snapshot.h"
#include "midi_service.h"
#include "parameters.h"
namespace slate {
enum class DiagnosticTransfer : uint8_t { idle, requested, encoding, sending, draining };
class MidiTransmit;
struct DiagnosticMidiAccess;
class DiagnosticMidi {
public:
    DiagnosticMidi() = default;

private:
    DiagnosticSnapshot snapshot_;
    uint8_t wire_[midi_sysex_wire_limit_bytes];
    uint32_t generation_;
    uint32_t pause_generation_;
    uint32_t started_us_;
    uint32_t profile_epoch_;
    uint8_t profile_groups_;
    uint8_t page_;
    DiagnosticParameterRequest parameter_request_;
    DiagnosticMscRequest msc_request_;
    uint16_t transaction_;
    uint16_t crc_;
    uint16_t payload_bytes_;
    uint16_t length_;
    uint16_t raw_offset_;
    DiagnosticOperation operation_;
    slate_midi_port port_;
    DiagnosticTransfer transfer_;
    uint16_t pause_transaction_;
    bool pause_transaction_valid_;

    friend struct DiagnosticMidiAccess;
    friend void reset_diagnostic_midi(DiagnosticMidi& service);
    friend void accept_diagnostic_request(void* context, slate_midi_port port, uint32_t generation,
                                          const uint8_t* bytes, uint32_t count);
    friend bool begin_diagnostic_reply(DiagnosticMidi& service, const RuntimeStatus& readings, uint32_t now_us,
                                       DiagnosticOperation& accepted_operation);
    friend DiagnosticTransfer diagnostic_transfer(const DiagnosticMidi& service);
    friend uint16_t diagnostic_next_pause_transaction(const DiagnosticMidi& service);
    friend bool diagnostic_reply_needs_status(const DiagnosticMidi& service);
    friend DiagnosticOperation requested_diagnostic_operation(const DiagnosticMidi& service);
    friend DiagnosticParameterRequest requested_diagnostic_parameter(const DiagnosticMidi& service);
    friend void set_diagnostic_parameter_reply(DiagnosticMidi& service, const DiagnosticParameterReply& reply);
    friend void set_diagnostic_tone_reply(DiagnosticMidi& service, bool accepted, float left, float right);
    friend DiagnosticMscRequest requested_diagnostic_msc(const DiagnosticMidi& service);
    friend void set_diagnostic_msc_reply(DiagnosticMidi& service, DiagnosticMscField field, uint32_t word);
    friend uint8_t requested_diagnostic_program_page(const DiagnosticMidi& service);
    friend void set_diagnostic_program_state(DiagnosticMidi& service, const uint32_t* header,
                                             const slate_parameter_value* values, uint16_t count);
};
void reset_diagnostic_midi(DiagnosticMidi& service);
void accept_diagnostic_request(void* context, slate_midi_port port, uint32_t generation, const uint8_t* bytes, uint32_t count);
bool begin_diagnostic_reply(DiagnosticMidi& service, const RuntimeStatus& readings, uint32_t now_us,
                            DiagnosticOperation& accepted_operation);
void service_diagnostic_reply(DiagnosticMidi& service, MidiService& midi, MidiTransmit& tx, uint32_t now_us);
DiagnosticTransfer diagnostic_transfer(const DiagnosticMidi& service);
uint16_t diagnostic_next_pause_transaction(const DiagnosticMidi& service);
bool diagnostic_reply_needs_status(const DiagnosticMidi& service);
DiagnosticOperation requested_diagnostic_operation(const DiagnosticMidi& service);
DiagnosticParameterRequest requested_diagnostic_parameter(const DiagnosticMidi& service);
void set_diagnostic_parameter_reply(DiagnosticMidi& service, const DiagnosticParameterReply& reply);
void set_diagnostic_tone_reply(DiagnosticMidi& service, bool accepted, float left, float right);
DiagnosticMscRequest requested_diagnostic_msc(const DiagnosticMidi& service);
void set_diagnostic_msc_reply(DiagnosticMidi& service, DiagnosticMscField field, uint32_t word);
uint8_t requested_diagnostic_program_page(const DiagnosticMidi& service);
void set_diagnostic_program_state(DiagnosticMidi& service, const uint32_t* header,
                                  const slate_parameter_value* values, uint16_t count);
}
#endif
#endif
