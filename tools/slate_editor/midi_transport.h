/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_EDITOR_MIDI_TRANSPORT_H
#define SLATE_EDITOR_MIDI_TRANSPORT_H

#include <cstdint>
#include <string>
#include <vector>

namespace slate_editor {

struct MidiEndpoint {
    std::string in_name;
    std::string out_name;
    bool is_cable1{};
};

/* Port pairs that belong to a Slate, selected by name. Opening a port locks out other programs, so ports of
 * other devices are never returned. */
std::vector<MidiEndpoint> slate_endpoints(const std::vector<std::string>& inputs,
                                          const std::vector<std::string>& outputs);

/* Abstract SysEx MIDI transport (WinMM in production, mockable in host unit tests). */
class MidiTransport {
public:
    virtual ~MidiTransport() = default;
    virtual std::vector<MidiEndpoint> enumerate_candidates() = 0;
    virtual bool open(const MidiEndpoint& endpoint) = 0;
    virtual void close() = 0;
    virtual bool is_open() const = 0;
    virtual bool send_sysex(const std::vector<uint8_t>& frame) = 0;
    virtual bool receive_sysex(std::vector<uint8_t>& frame, uint32_t timeout_ms) = 0;
};

#if defined(_WIN32)
class WinMmTransport final : public MidiTransport {
public:
    WinMmTransport();
    ~WinMmTransport() override;

    std::vector<MidiEndpoint> enumerate_candidates() override;
    bool open(const MidiEndpoint& endpoint) override;
    void close() override;
    bool is_open() const override;
    bool send_sysex(const std::vector<uint8_t>& frame) override;
    bool receive_sysex(std::vector<uint8_t>& frame, uint32_t timeout_ms) override;

private:
    struct Impl;
    Impl* impl_{nullptr};
};
#elif defined(__linux__)
class AlsaRawMidiTransport final : public MidiTransport {
public:
    AlsaRawMidiTransport();
    ~AlsaRawMidiTransport() override;

    std::vector<MidiEndpoint> enumerate_candidates() override;
    bool open(const MidiEndpoint& endpoint) override;
    void close() override;
    bool is_open() const override;
    bool send_sysex(const std::vector<uint8_t>& frame) override;
    bool receive_sysex(std::vector<uint8_t>& frame, uint32_t timeout_ms) override;

private:
    struct Impl;
    Impl* impl_{nullptr};
};
#endif

} // namespace slate_editor
#endif
