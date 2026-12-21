/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PUBLIC_OBJECT_TRANSFER_H
#define SLATE_PUBLIC_OBJECT_TRANSFER_H

#include "public_midi.h"

namespace slate {
class PublicObjectTransfer {
public:
    enum class Phase : uint8_t {
        idle,
        capture,
        prepare,
        exporting,
        importing,
        publishing,
        final_export,
        export_failed
    };

    enum class ChunkAction : uint8_t {
        handled,
        wait_for_slice
    };

    struct ChunkReply {
        public_sysex::Message message{};
        public_sysex::Reply reply{};
        bool failed{}, final_export{};
    };

    bool active() const {
        return phase_ != Phase::idle && phase_ != Phase::final_export && phase_ != Phase::export_failed;
    }
    bool idle() const { return phase_ == Phase::idle; }
    Phase phase() const { return phase_; }
    bool publishing() const { return phase_ == Phase::publishing; }
    bool chunk_pending() const { return chunk_pending_; }
    public_sysex::Source source() const { return source_; }
    public_sysex::Target target() const { return target_; }
    const PublicMidi::PatternTarget& pattern() const { return pattern_; }
    uint16_t id() const { return id_; }
    uint8_t last_sequence() const { return last_sequence_; }
    const uint8_t* chunk_data() const { return chunk_; }
    uint16_t chunk_count() const {
        return static_cast<uint16_t>((length_ + public_sysex::chunk_bytes - 1u) / public_sysex::chunk_bytes);
    }

    bool matches(public_sysex::Source source, uint16_t id, public_sysex::Target target) const {
        return phase_ != Phase::idle && id_ == id && target_ == target && source_ == source;
    }
    bool current(uint32_t now, bool source_allowed) const;
    bool matches_confirm_retry(public_sysex::Source source, uint16_t id,
                               const public_sysex::Request& request, public_sysex::Status& status) const;

    void revoke_source(slate_midi_port port, uint16_t groups, bool discontinuity);
    void renew_source(const slate_midi_capture_epoch (&before)[SLATE_MIDI_PORT_COUNT],
                      const MidiInputBoundary& boundary);
    void expire_if_stale(uint32_t now, bool source_allowed);

    void begin(bool import, public_sysex::Source source, public_sysex::Target target,
               const PublicMidi::PatternTarget& pattern, uint16_t id, uint16_t length, uint32_t now);
    bool handle_existing_begin(bool import, const PublicMidi::PatternTarget& pattern, uint16_t length,
                               uint32_t now, public_sysex::Reply& reply);
    ChunkAction handle_chunk(bool import, const public_sysex::Request& request,
                             public_sysex::Reply& reply, uint32_t now);
    void touch(uint32_t now) { progress_ = now; }

    void set_commit(const PublicMidi::Mutation& commit) { commit_ = commit; }
    void begin_publishing(const PublicMidi::Mutation& commit, uint32_t now);
    void finish_capture(bool ok);
    void service_prepare(preset::Codec& codec);
    bool service_chunk(preset::Codec& codec, ChunkReply& out);
    void finish_chunk(const ChunkReply& sent, uint32_t now);

    void complete() { phase_ = Phase::idle; }
    void abort() { phase_ = Phase::idle; }
    void finish_import(FatStatus result, PublicMidi& midi, uint32_t now);

private:
    public_sysex::Source source_{};
    PublicMidi::Mutation commit_{};
    uint32_t started_{}, progress_{};
    // A Pattern transfer's resident pair, or an A/B import's expected (sound_incarnation, sound_revision).
    PublicMidi::PatternTarget pattern_{};
    uint16_t id_{}, length_{}, chunk_size_{};
    uint8_t last_sequence_{}, cursor_{};
    public_sysex::Target target_{};
    Phase phase_{};
    bool revoked_{}, chunk_pending_{};
    uint8_t chunk_[public_sysex::chunk_bytes]{};
};
}
#endif
