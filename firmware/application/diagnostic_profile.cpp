/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "diagnostic_snapshot.h"
#include "byte_order.h"
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#include "application_format.h"
#include "audio_output.h"
#include "clock.h"
#include <limits.h>
extern "C" const uint8_t __slate_image_metadata_start__[];
namespace {
uint32_t manifest_word(uint32_t offset) { return slate::le32(__slate_image_metadata_start__ + offset); }
}
uint32_t slate::capture_profile(DiagnosticSnapshot& snapshot, DiagnosticOperation operation,
                                uint32_t epoch, uint32_t groups, uint32_t page) {
    const auto& window = timing_profile_window();
    bool status = true;
    if (operation == DiagnosticOperation::profile_arm) {
        if (page != 0 || !timing_profile_arm(epoch, groups)) return 0;
    } else if (operation == DiagnosticOperation::profile_stop) {
        if (page != 0 || groups != 0 || !timing_profile_stop(epoch)) return 0;
    } else if (operation == DiagnosticOperation::profile_status) {
        if (page != 0 || groups != 0 || (epoch != 0 && epoch != window.epoch)) return 0;
    } else if (operation == DiagnosticOperation::profile_page) {
        if (groups != 0 || epoch != window.epoch || window.state != ProfileState::frozen ||
            page >= profile_page_count) return 0;
        status = false;
    } else return 0;
    const auto header = [&](ProfileHeaderField field, uint32_t value) {
        snapshot.words[static_cast<uint32_t>(field)] = value;
    };
    header(ProfileHeaderField::tag, profile_tag);
    header(ProfileHeaderField::version, profile_version);
    header(ProfileHeaderField::schema_id, profile_schema_id);
    header(ProfileHeaderField::epoch, window.epoch);
    header(ProfileHeaderField::state, static_cast<uint32_t>(window.state));
    header(ProfileHeaderField::groups, window.groups);
    header(ProfileHeaderField::flags, window.flags);
    header(ProfileHeaderField::page_index, status ? profile_status_page : page);
    header(ProfileHeaderField::page_count, profile_page_count);
    const auto body = [&](auto field, uint32_t value) {
        snapshot.words[profile_header_words + static_cast<uint32_t>(field)] = value;
    };
    if (status || page == 0) {
        body(ProfileMetadataField::blocks, window.blocks);
        body(ProfileMetadataField::first_block, window.first_block);
        body(ProfileMetadataField::last_block, window.last_block);
        body(ProfileMetadataField::scope_count, SLATE_PROFILE_SCOPE_COUNT);
        body(ProfileMetadataField::a_engine, window.engines[0]);
        body(ProfileMetadataField::b_engine, window.engines[1]);
        body(ProfileMetadataField::core_clock_hz, SLATE_CORE_CLOCK_HZ);
        body(ProfileMetadataField::block_frames, SLATE_AUDIO_BLOCK_FRAMES);
        body(ProfileMetadataField::block_budget_cycles, SLATE_AUDIO_BLOCK_CYCLES);
        body(ProfileMetadataField::admission_block, window.admission.block);
        body(ProfileMetadataField::admission_context, window.admission.events |
            (window.admission.timbres << profile_admission_timbre_shift) |
            (window.admission.members[0] << profile_admission_a_member_shift) |
            (window.admission.members[1] << profile_admission_b_member_shift));
        body(ProfileMetadataField::maximum_deferred_event_age_us,
             window.maximum_deferred_event_age_us);
        for (uint32_t index = 0; index < profile_event_offset_words; ++index)
            snapshot.words[profile_header_words + static_cast<uint32_t>(ProfileMetadataField::admission_offsets_0) + index] =
                window.admission.event_offsets[index];
        for (uint32_t index = 0; index < profile_histogram_bins; ++index)
            snapshot.words[profile_header_words + static_cast<uint32_t>(ProfileMetadataField::histogram_0) + index] =
                window.histogram[index];
        for (uint32_t index = 0; index < profile_identity_words; ++index) {
            const uint32_t offset = index * diagnostic_format::word_bytes;
            snapshot.words[profile_header_words + static_cast<uint32_t>(ProfileMetadataField::source_identity_0) + index] =
                manifest_word(SLATE_APPLICATION_SOURCE_IDENTITY_FIELD_OFFSET_BYTES + offset);
            snapshot.words[profile_header_words + static_cast<uint32_t>(ProfileMetadataField::image_digest_0) + index] =
                manifest_word(SLATE_APPLICATION_DIGEST_FIELD_OFFSET_BYTES + offset);
        }
        return profile_header_words + profile_metadata_words;
    }
    if (page <= profile_peak_pages) {
        const auto& peak = window.peak;
        body(ProfilePeakField::block, peak.block);
        body(ProfilePeakField::cycles, peak.cycles);
        body(ProfilePeakField::events, peak.context.events);
        body(ProfilePeakField::segments, peak.context.segments);
        body(ProfilePeakField::flags, peak.context.flags);
        body(ProfilePeakField::a_engine, peak.context.engines[0]);
        body(ProfilePeakField::b_engine, peak.context.engines[1]);
        body(ProfilePeakField::a_members, peak.context.members[0]);
        body(ProfilePeakField::b_members, peak.context.members[1]);
        body(ProfilePeakField::a_invocations, peak.render_invocations[0]);
        body(ProfilePeakField::b_invocations, peak.render_invocations[1]);
        body(ProfilePeakField::a_frames, peak.render_frames[0]);
        body(ProfilePeakField::b_frames, peak.render_frames[1]);
        body(ProfilePeakField::event_timbres, peak.context.event_timbres);
        for (uint32_t index = 0; index < profile_event_offset_words; ++index)
            snapshot.words[profile_header_words + static_cast<uint32_t>(ProfilePeakField::event_offsets_0) + index] =
                peak.context.event_offsets[index];
        const uint32_t first = (page - 1) * profile_peak_scopes_per_page;
        uint32_t count = SLATE_PROFILE_SCOPE_COUNT - first;
        if (count > profile_peak_scopes_per_page) count = profile_peak_scopes_per_page;
        for (uint32_t index = 0; index < count; ++index)
            snapshot.words[profile_header_words + profile_peak_words + index] = peak.scope_cycles[first + index];
        return profile_header_words + profile_peak_words + count;
    }
    const uint32_t first = (page - profile_peak_pages - 1) * profile_statistics_per_page;
    uint32_t count = SLATE_PROFILE_SCOPE_COUNT - first;
    if (count > profile_statistics_per_page) count = profile_statistics_per_page;
    for (uint32_t index = 0; index < count; ++index) {
        const uint32_t scope = first + index;
        const auto& statistics = window.scopes[scope];
        const uint32_t base = profile_header_words + index * profile_statistics_words;
        const auto field = [&](ProfileStatisticsField name, uint32_t value) {
            snapshot.words[base + static_cast<uint32_t>(name)] = value;
        };
        field(ProfileStatisticsField::scope, scope);
        field(ProfileStatisticsField::cycles_low, static_cast<uint32_t>(statistics.total_cycles));
        field(ProfileStatisticsField::cycles_high, static_cast<uint32_t>(statistics.total_cycles >> (CHAR_BIT * diagnostic_format::word_bytes)));
        field(ProfileStatisticsField::invocations, statistics.invocations);
        field(ProfileStatisticsField::active_blocks, statistics.active_blocks);
        field(ProfileStatisticsField::maximum_cycles, statistics.maximum_cycles);
        field(ProfileStatisticsField::processed_frames, statistics.processed_frames);
    }
    return profile_header_words + count * profile_statistics_words;
}
#endif
