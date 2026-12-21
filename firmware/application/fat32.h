/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FAT32_H
#define SLATE_FAT32_H
#include <climits>
#include "fat32_volume.h"
#include "preset_layout.h"
#include "storage_status.h"
#include "time_units.h"
#include "wavetable_format.h"
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif

namespace slate {
struct FatPage { uint16_t occupied; };
struct FatHandle { uint32_t epoch, identity; };
// Files live at SLATE/CONFIG.SLT, SLATE/WAVES/Wnnn.BIN, SLATE/PROJ/Pppp/<file> and
// SLATE/PROJ/Pppp/Ggg/Bbbb/<file>. Programs and Patterns sit in the bank folder; a Project sits in the
// project folder. Record files hold fixed slots; wavetable banks are sequential streams.
// Library folders include every owned entry, dot entries and bounded spare entries.
inline constexpr uint16_t library_dot_entries = 2, library_spare_entries = 64;
static_assert(preset::project_count + library_dot_entries + library_spare_entries <= fat::library_limit &&
              wavetable_format::max_banks + library_dot_entries + library_spare_entries <= fat::library_limit,
              "PROJ and WAVES scan bound");
class Fat32 {
public:
    static constexpr uint8_t page_slots = sizeof(FatPage::occupied) * CHAR_BIT;
    static constexpr uint16_t project_sectors =
        (preset::project_local_max_bytes + msc_sector_bytes - 1) / msc_sector_bytes;
    static constexpr uint16_t sector_map_capacity =
        project_sectors > page_slots ? project_sectors : page_slots;
    static_assert(sector_map_capacity <= UINT8_MAX);
    static constexpr uint32_t job_duration_us = fat::job_duration_us;
    FatStatus status() const { return status_; }
    uint32_t epoch() const { return epoch_; }
    uint16_t scanned() const { return scanned_; }
    bool current(FatHandle handle) const;
    FatStatus availability(uint32_t epoch) const;
    // The project selects SLATE/PROJ/Pppp and a banked kind's bank its Ggg/Bbbb folder; Config ignores the project,
    // and Config and Project admit bank zero only.
    FatStatus browse(uint32_t epoch, preset::Kind kind, uint16_t first, uint32_t now_us, FatHandle& handle,
                     uint8_t project = 0, uint8_t bank = 0);
    FatStatus open(uint32_t epoch, preset::Kind kind, uint16_t slot, uint32_t now_us, FatHandle& handle,
                   uint8_t project = 0, uint8_t bank = 0);
    FatStatus locate(uint32_t epoch, preset::Kind kind, uint16_t slot, uint32_t now_us, FatHandle& handle,
                     uint8_t project = 0, uint8_t bank = 0);
    FatStatus scan_banks(uint32_t epoch, preset::Kind kind, uint8_t project, uint32_t now_us, FatHandle& handle,
                         uint8_t* banks);
    FatStatus scan_waves(uint32_t epoch, uint32_t now_us, FatHandle& handle, uint8_t* bitmap);
    FatStatus stream_read(uint32_t epoch, uint8_t number, uint32_t now_us, FatHandle& handle);
    FatStatus seek(FatHandle handle, uint32_t absolute_offset, uint32_t byte_count);
    uint32_t length() const { return length_; }
    uint32_t position() const { return position_; }
    bool write_started() const { return write_started_; }
    FatStatus begin_write(FatHandle handle, uint16_t bytes);
    FatStatus clear_pattern_record(FatHandle handle);
    uint8_t* write_span(FatHandle handle, uint16_t& bytes);
    void advance_write(FatHandle handle, uint16_t bytes);
    bool page(FatHandle handle, FatPage& result) const;
    uint16_t read(FatHandle handle, uint8_t* destination, uint16_t capacity);
    bool close(FatHandle handle);

    template<typename BlockDevice>
    void step(BlockDevice& device, uint32_t now_us) {
#if defined(SLATE_TIMING)
        ForegroundProbe probe(sector_ == Sector::probe || sector_ == Sector::file || sector_ == Sector::record_data
            ? SLATE_TIMING_RECORD_IO : SLATE_TIMING_FAT_TRAVERSAL,
            request_.identity || status_ == FatStatus::pending);
#endif
        const auto media = device.status();
        synchronize(media, now_us);
        if (request_.identity) {
            const auto completion = device.take(request_);
            if (completion.status == SectorStatus::pending) {
#if defined(SLATE_TIMING)
                probe.attribute_to(SLATE_TIMING_SECTOR_WAIT);
#endif
                return;
            }
            request_ = {};
            if (discard_) { discard_ = false; return; }
            if (completion.status == SectorStatus::ok) accept(completion.bytes);
            else if (completion.status == SectorStatus::media && sector_ == Sector::mount && lba_ == 0)
                mount_retry_elapsed_us_ = (now_us - started_) + mount_poll_us;
            else io_failure(completion.status);
        } else if (status_ == FatStatus::pending) {
            if (sector_ == Sector::mount && now_us - started_ < mount_retry_elapsed_us_) return;
            const auto admitted = write_request_ ? device.write(epoch_, lba_, buffer_, now_us, request_) :
                device.read(epoch_, lba_, now_us, request_);
            if (admitted == SectorStatus::pending) write_started_ |= write_request_;
            else if (admitted != SectorStatus::busy) io_failure(admitted);
        }
    }

private:
    enum class Job : uint8_t { mount, browse, open, locate, stream_read, scan_banks, scan_waves };
    enum class Sector : uint8_t { mount, link, mirror, directory, probe, file, record_data, stream_data,
        info, store_info, free_fat, free_mirror, store_fat, store_mirror, clear_data, tail_fat, tail_mirror,
        read_marker, write_marker, read_entry, write_entry };
    enum class Chain : uint8_t { directory, file };
    static constexpr uint8_t slate_level = 1, projects_level = 2, project_level = 3, group_level = 4, bank_level = 5,
        directory_levels = bank_level + 1;
    static constexpr uint8_t group_count = preset::bank_count / preset::banks_per_group;
    struct Container {
        uint32_t first;
        bool read_only;
    };
    char filename_[fat::short_name_bytes + 1]{};
    char dir_name_[fat::short_name_bytes + 1]{};
    enum class Creation : uint8_t { directory, file, extend };
    struct DirectorySpace {
        uint32_t entry_lba, following_lba, tail;
        uint16_t offset;
    } space_{};
    Creation creation_{};
    uint32_t free_cursor_{}, first_free_{}, new_head_{}, batch_base_{};
    uint16_t needed_{}, remaining_{};
    union {
        uint8_t free_indices_[FatVolume::fat_entries_per_sector];
        uint32_t record_lbas_[sector_map_capacity]{};
        struct {
            uint32_t groups[group_count], banks[preset::banks_per_group];
        } folders_;
    };
    uint8_t batch_count_{}, clear_index_{}, clear_sector_{};
    bool allocating_{}, prechecked_{}, linking_tail_{}, write_request_{}, write_started_{}, created_{};
    FatVolume volume_{};
    fat::DirectoryPath<fat::root_limit> root_path_{};
    fat::DirectoryPath<fat::slate_limit> slate_path_{};
    fat::DirectoryPath<fat::library_limit> projects_path_{};
    fat::DirectoryPath<fat::project_limit> project_path_{};
    fat::DirectoryPath<fat::group_limit> group_path_{};
    fat::DirectoryPath<fat::bank_limit> bank_path_{};
    uint8_t* banks_{};
    Container container_{};
    alignas(uint32_t) uint8_t buffer_[msc_sector_bytes]{};
    uint32_t length_{}, position_{}, read_end_{}, entry_bytes_{};
    FatPage page_{};
    FatStatus status_{};
    Job job_{};
    Sector sector_{};
    Chain chain_{};
    SectorRequest request_{};
    preset::Kind kind_{};
    static constexpr uint32_t mount_poll_us = 100 * SLATE_MICROSECONDS_PER_MILLISECOND;
    uint32_t mount_retry_elapsed_us_{};
    uint32_t epoch_{}, identity_{}, started_{}, duration_{}, lba_{}, last_lba_{};
    uint32_t child_cluster_{}, cluster_{}, next_{}, stream_lba_{};
    uint32_t directory_first_[directory_levels]{};
    uint16_t scanned_{}, slot_{}, available_{};
    uint16_t sector_used_{}, mapped_sectors_{};
    uint8_t sector_index_{}, map_index_{}, probe_index_{}, probe_count_{};
    uint8_t level_{}, depth_{}, project_{}, bank_{}, group_index_{}, bank_index_{};
    bool mounted_{}, discard_{};

    bool stream_job() const { return job_ == Job::stream_read; }
    bool waves_job() const { return job_ == Job::stream_read || job_ == Job::scan_waves; }
    bool creating_job() const { return job_ == Job::locate; }
    FatStatus submit(Job job, uint32_t epoch, preset::Kind kind, uint16_t slot,
                     uint32_t now_us, FatHandle& handle, uint8_t project, uint8_t bank);
    FatStatus begin(Job job, uint8_t project, uint8_t bank, uint32_t now_us, FatHandle& handle);
    void synchronize(MscStatus media, uint32_t now_us);
    void fail(FatStatus status);
    void io_failure(SectorStatus status);
    void queue_sector(Sector sector, uint32_t lba, bool write = false);
    void lookup();
    void start_creation();
    void scan_free(const uint8_t* mirror);
    void clear_cluster_sector();
    void publish_allocation();
    void write_entry(const uint8_t* bytes);
    void accept(const uint8_t* bytes);
    bool directory_cluster(uint32_t cluster) const;
    void set_child_name();
    uint16_t chain_limit() const;
    uint16_t file_clusters() const;
    bool push_directory(uint32_t cluster);
    void enter_directory(uint32_t cluster);
    void enter_file(uint32_t cluster);
    void directory(const uint8_t* bytes);
    void finish_directory();
    void selected_entry(const uint8_t* entry);
    void collect_bank_entry(const uint8_t* entry);
    void collect_wave_entry(const uint8_t* entry);
    void advance_bank_scan();
    void enter_scan_directory(uint8_t level, uint32_t cluster);
    void map_cluster();
    static constexpr uint8_t links_per_step = 32;
    static constexpr uint8_t allocations_per_step = FatVolume::fat_entries_per_sector / 2;
    void file_links(const uint8_t* mirror);
    void stream_cluster();
    void probe(const uint8_t* bytes);
    void fetch_file();
    void accept_file(const uint8_t* bytes);
    void advance_stream();
    void set_available();
};
}
#endif
