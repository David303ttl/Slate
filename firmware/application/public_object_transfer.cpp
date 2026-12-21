/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "public_object_transfer.h"
#include "bytes_equal.h"
#include "elapsed_time.h"
#include <cstring>

namespace slate {
using namespace public_sysex;

bool PublicObjectTransfer::current(uint32_t now, bool source_allowed) const {
    return !revoked_ && !elapsed(now, progress_, idle_timeout_us) &&
           !elapsed(now, started_, absolute_timeout_us) && source_allowed;
}

bool PublicObjectTransfer::matches_confirm_retry(Source source, uint16_t id,
                                                 const Request& request, Status& status) const {
    if (phase_ != Phase::publishing || source_ != source || commit_.message.transaction != id)
        return false;
    status = commit_.matches(request) ? Status::busy : Status::sequence;
    return true;
}

void PublicObjectTransfer::revoke_source(slate_midi_port port, uint16_t groups, bool discontinuity) {
    if (phase_ != Phase::idle && source_.port == port && (discontinuity || (groups & presets_group) != 0))
        revoked_ = true;
}

void PublicObjectTransfer::renew_source(const slate_midi_capture_epoch (&before)[SLATE_MIDI_PORT_COUNT],
                                        const MidiInputBoundary& boundary) {
    const auto port = static_cast<uint8_t>(source_.port);
    if (port < SLATE_MIDI_PORT_COUNT && source_.generation == before[port].generation)
        source_.generation = boundary.generations[port];
}

void PublicObjectTransfer::expire_if_stale(uint32_t now, bool source_allowed) {
    if (phase_ != Phase::idle && phase_ != Phase::publishing && !current(now, source_allowed))
        phase_ = Phase::idle;
}

void PublicObjectTransfer::begin(bool import, Source source, Target target,
                                 const PublicMidi::PatternTarget& pattern, uint16_t id, uint16_t length, uint32_t now) {
    *this = {};
    source_ = source;
    target_ = target;
    pattern_ = pattern;
    phase_ = import ? Phase::importing : Phase::capture;
    id_ = id;
    length_ = length;
    started_ = progress_ = now;
}

bool PublicObjectTransfer::handle_existing_begin(bool import, const PublicMidi::PatternTarget& pattern, uint16_t length,
                                                 uint32_t now, Reply& reply) {
    const bool importing = phase_ == Phase::importing || phase_ == Phase::publishing;
    if (phase_ == Phase::export_failed) {
        phase_ = Phase::idle;
        reply.status = import ? Status::sequence : Status::rejected;
        return true;
    }
    if (importing != import || (import && length != length_) ||
        (target_ == Target::pattern &&
         (pattern.kind != pattern_.kind || pattern.timbre != pattern_.timbre ||
          pattern.slot != pattern_.slot || pattern.incarnation != pattern_.incarnation ||
          pattern.revision != pattern_.revision))) {
        reply.status = Status::sequence;
        return true;
    }
    if (phase_ == Phase::final_export) {
        reply.status = Status::sequence;
        return true;
    }
    progress_ = now;
    if (!import && phase_ != Phase::exporting) {
        reply.status = Status::busy;
        return true;
    }
    if (!import) {
        reply.put_le(0, length_, object_length_bytes);
        reply.size = object_length_bytes;
    }
    return true;
}

PublicObjectTransfer::ChunkAction PublicObjectTransfer::handle_chunk(bool import, const Request& request,
                                                                     Reply& reply, uint32_t now) {
    const auto sequence = request.message.sequence;
    const auto count = chunk_count();
    const bool importing = phase_ == Phase::importing || phase_ == Phase::publishing;
    if (import != importing || sequence == 0 || sequence > count) {
        reply.status = Status::sequence;
        return ChunkAction::handled;
    }
    if (phase_ != Phase::exporting && phase_ != Phase::importing && phase_ != Phase::final_export) {
        reply.status = Status::busy;
        return ChunkAction::handled;
    }
    const uint16_t offset = static_cast<uint16_t>((sequence - 1u) * chunk_bytes);
    const uint16_t remaining = static_cast<uint16_t>(length_ - offset);
    const auto length = static_cast<uint16_t>(remaining < chunk_bytes ? remaining : chunk_bytes);
    const auto* data = request.body + import_chunk_request_data_offset;
    if (request.size != session_bytes + (import ? length : 0u)) {
        reply.status = Status::invalid;
        return ChunkAction::handled;
    }
    if (sequence == last_sequence_) {
        if (import && !bytes_equal(chunk_, data, length)) {
            reply.status = Status::sequence;
            return ChunkAction::handled;
        }
        progress_ = now;
        if (chunk_pending_) return ChunkAction::wait_for_slice;
        if (!import) {
            reply.size = length;
            reply.uses_object_chunk = true;
        }
        return ChunkAction::handled;
    }
    if (chunk_pending_ || sequence != last_sequence_ + 1u) {
        reply.status = Status::sequence;
        return ChunkAction::handled;
    }
    last_sequence_ = static_cast<uint8_t>(sequence);
    chunk_size_ = length;
    cursor_ = 0;
    chunk_pending_ = true;
    progress_ = now;
    if (import) std::memcpy(chunk_, data, length);
    return ChunkAction::wait_for_slice;
}

void PublicObjectTransfer::begin_publishing(const PublicMidi::Mutation& commit, uint32_t now) {
    commit_ = commit;
    phase_ = Phase::publishing;
    progress_ = now;
}

void PublicObjectTransfer::finish_capture(bool ok) {
    phase_ = ok ? Phase::prepare : Phase::export_failed;
}

void PublicObjectTransfer::service_prepare(preset::Codec& codec) {
    if (codec.prepare(preset::codec_slice_bytes)) {
        length_ = codec.encoded_size();
        phase_ = Phase::exporting;
    } else if (codec.result() != preset::Result::working) phase_ = Phase::export_failed;
}

bool PublicObjectTransfer::service_chunk(preset::Codec& codec, ChunkReply& out) {
    const bool import = phase_ == Phase::importing;
    const uint16_t remaining = chunk_size_ - cursor_;
    if (remaining) {
        const auto count = remaining < preset::codec_slice_bytes ? remaining : preset::codec_slice_bytes;
        auto* bytes = chunk_ + cursor_;
        if (import) {
            (void)codec.read(bytes, count);
            cursor_ = static_cast<uint8_t>(cursor_ + count);
        } else cursor_ = static_cast<uint8_t>(cursor_ + codec.write(bytes, count));
    }
    const auto result = codec.result();
    out.failed = result != preset::Result::working && result != preset::Result::complete;
    if (!out.failed && cursor_ < chunk_size_) return false;
    out.final_export = !import && result == preset::Result::complete;
    out.reply = Reply{out.failed ? Status::invalid : Status::ok};
    if (!import && !out.failed) {
        out.reply.size = chunk_size_;
        out.reply.uses_object_chunk = true;
    }
    out.message = {id_, last_sequence_, import ? public_sysex::Command::import_chunk : public_sysex::Command::export_chunk,
                   target_};
    return true;
}

void PublicObjectTransfer::finish_chunk(const ChunkReply& sent, uint32_t now) {
    chunk_pending_ = false;
    progress_ = now;
    if (sent.failed) phase_ = Phase::idle;
    else if (sent.final_export) phase_ = Phase::final_export;
}

void PublicObjectTransfer::finish_import(FatStatus result, PublicMidi& midi, uint32_t now) {
    const Reply reply{result == FatStatus::loaded ? Status::ok :
                      result == FatStatus::stale || result == FatStatus::timeout ? Status::cancelled : Status::rejected};
    midi.remember(source_, commit_, reply, now, presets_group);
    phase_ = Phase::idle;
}

}
