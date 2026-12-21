/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "fat32.h"
#include "elapsed_time.h"
#include "bytes_equal.h"
#include "decimal_text.h"
#include "wavetable_format.h"
#include <cstring>

namespace slate {
namespace {
using preset::Kind;
using namespace fat;
constexpr uint8_t read_only_flag = 0x01, archive_flag = 0x20;

constexpr uint16_t record_sectors(Kind kind) {
    return (preset::local_max_bytes(kind) + msc_sector_bytes - 1) / msc_sector_bytes;
}
static_assert(record_sectors(Kind::config) == 1, "Config must fit one sector");
static_assert(record_sectors(Kind::program) <= Fat32::sector_map_capacity &&
              record_sectors(Kind::project) <= Fat32::sector_map_capacity,
              "Program and Project extents must fit the record sector map");
constexpr bool pattern_extents_fit() {
    for (const auto& layout : preset::pattern_kinds)
        if (record_sectors(static_cast<Kind>(layout.kind)) > Fat32::sector_map_capacity) return false;
    return true;
}
static_assert(pattern_extents_fit(), "Pattern extents must fit the record sector map");
constexpr uint16_t total_sectors(Kind kind) { return record_sectors(kind) * preset::slot_count(kind); }
void folder_name(char prefix, uint8_t number, uint8_t digits, char* name) {
    std::memset(name, ' ', short_name_bytes);
    name[0] = prefix;
    write_decimal_digits(name + 1, digits, number);
}
bool folder_number(const uint8_t* entry, char prefix, uint8_t digits, uint8_t& number) {
    if (entry[0] != static_cast<uint8_t>(prefix)) return false;
    uint32_t value = 0;
    if (!read_decimal_digits(entry + 1, digits, value)) return false;
    for (uint8_t i = digits + 1; i < short_name_bytes; ++i)
        if (entry[i] != ' ') return false;
    number = static_cast<uint8_t>(value);
    return value <= UINT8_MAX;
}
}
bool Fat32::current(FatHandle handle) const {
    return mounted_ && status_ != FatStatus::ready && handle.identity && handle.identity == identity_ && handle.epoch == epoch_;
}
bool Fat32::page(FatHandle handle, FatPage& result) const {
    if (!current(handle) || status_ != FatStatus::page) return false;
    result = page_;
    return true;
}
FatStatus Fat32::browse(uint32_t epoch, Kind kind, uint16_t first, uint32_t now_us, FatHandle& handle,
                        uint8_t project, uint8_t bank) {
    return submit(Job::browse, epoch, kind, first, now_us, handle, project, bank);
}
FatStatus Fat32::open(uint32_t epoch, Kind kind, uint16_t slot, uint32_t now_us, FatHandle& handle, uint8_t project,
                      uint8_t bank) {
    return submit(Job::open, epoch, kind, slot, now_us, handle, project, bank);
}
FatStatus Fat32::locate(uint32_t epoch, Kind kind, uint16_t slot, uint32_t now_us, FatHandle& handle,
                        uint8_t project, uint8_t bank) {
    return submit(Job::locate, epoch, kind, slot, now_us, handle, project, bank);
}
FatStatus Fat32::scan_banks(uint32_t epoch, Kind kind, uint8_t project, uint32_t now_us, FatHandle& handle,
                            uint8_t* banks) {
    if (!preset::banked_kind(kind)) return FatStatus::range;
    banks_ = banks;
    const auto admitted = submit(Job::scan_banks, epoch, kind, 1, now_us, handle, project, 0);
    if (admitted == FatStatus::pending && banks) std::memset(banks, 0, preset::bank_count / CHAR_BIT);
    return admitted;
}
FatStatus Fat32::availability(uint32_t epoch) const {
    if (!mounted_) return status_ == FatStatus::pending ? FatStatus::busy : status_;
    if (epoch != epoch_) return FatStatus::stale;
    if (status_ == FatStatus::pending || status_ == FatStatus::bytes || status_ == FatStatus::end ||
        status_ == FatStatus::located || status_ == FatStatus::input || request_.identity)
        return FatStatus::busy;
    return FatStatus::ready;
}

FatStatus Fat32::submit(Job job, uint32_t epoch, Kind kind, uint16_t slot,
                        uint32_t now_us, FatHandle& handle, uint8_t project, uint8_t bank) {
    handle = {};
    const auto available = availability(epoch);
    if (available != FatStatus::ready) return available;
    if (preset::kind_file(kind) == nullptr) return FatStatus::range;
    if (kind == Kind::config ? slot != preset::config_slot : slot == 0 || slot > preset::slot_count(kind))
        return FatStatus::range;
    const bool banked = preset::banked_kind(kind);
    if (kind != Kind::config && project >= preset::project_count) return FatStatus::range;
    if (bank >= (banked ? preset::bank_count : 1)) return FatStatus::range;
    kind_ = kind;
    slot_ = slot;
    std::memcpy(filename_, preset::kind_file(kind), short_name_bytes);
    entry_bytes_ = uint32_t{total_sectors(kind)} * msc_sector_bytes;
    depth_ = job == Job::scan_banks ? project_level : kind == Kind::config ? slate_level :
             banked ? bank_level : project_level;
    length_ = 0;
    return begin(job, project, bank, now_us, handle);
}
FatStatus Fat32::scan_waves(uint32_t epoch, uint32_t now_us, FatHandle& handle, uint8_t* bitmap) {
    handle = {};
    const auto available = availability(epoch);
    if (available != FatStatus::ready) return available;
    if (bitmap == nullptr) return FatStatus::range;
    banks_ = bitmap;
    depth_ = projects_level;
    length_ = 0;
    std::memset(bitmap, 0, wavetable_format::max_banks / CHAR_BIT);
    return begin(Job::scan_waves, 0, 0, now_us, handle);
}
FatStatus Fat32::stream_read(uint32_t epoch, uint8_t number, uint32_t now_us, FatHandle& handle) {
    handle = {};
    const auto available = availability(epoch);
    if (available != FatStatus::ready) return available;
    folder_name(preset::wave_file_prefix, number, preset::wave_file_digits, filename_);
    std::memcpy(filename_ + base_name_bytes, preset::wave_file_extension, extension_bytes);
    depth_ = projects_level;
    length_ = 0;
    return begin(Job::stream_read, 0, 0, now_us, handle);
}
FatStatus Fat32::begin(Job job, uint8_t project, uint8_t bank, uint32_t now_us, FatHandle& handle) {
    if (identity_ == UINT32_MAX) return FatStatus::range;
    handle = {epoch_, ++identity_};
    job_ = job;
    write_started_ = created_ = prechecked_ = false;
    project_ = project;
    bank_ = bank;
    group_index_ = bank_index_ = 0;
    if (job == Job::scan_banks) std::memset(&folders_, 0, sizeof(folders_));
    started_ = now_us;
    duration_ = job_duration_us;
    page_ = {};
    lookup();
    return status_;
}
void Fat32::lookup() {
    space_ = {};
    container_ = {};
    child_cluster_ = 0;
    root_path_.count = slate_path_.count = projects_path_.count = project_path_.count = 0;
    group_path_.count = bank_path_.count = 0;
    map_index_ = probe_index_ = 0;
    mapped_sectors_ = 0;
    scanned_ = 0;
    position_ = read_end_ = available_ = 0;
    level_ = 0;
    set_child_name();
    directory_first_[0] = volume_.root;
    enter_directory(volume_.root);
}
bool Fat32::close(FatHandle handle) {
    if (!current(handle)) return false;
    fail(FatStatus::ready);
    return true;
}
void Fat32::fail(FatStatus status) {
    status_ = status;
    available_ = 0;
    discard_ = request_.identity != 0;
}
void Fat32::io_failure(SectorStatus status) {
    if (status == SectorStatus::stale || status == SectorStatus::removed || status == SectorStatus::absent)
        fail(FatStatus::stale);
    else if (status == SectorStatus::timeout) fail(FatStatus::timeout);
    else if (status == SectorStatus::read_only) fail(FatStatus::read_only);
    else fail(write_request_ ? FatStatus::write_fail : FatStatus::io);
}
void Fat32::synchronize(MscStatus media, uint32_t now_us) {
    if (media.state != MediaState::ready) {
        mounted_ = false;
        epoch_ = 0;
        fail(media.state == MediaState::absent ? FatStatus::absent :
             media.state == MediaState::rejected ? FatStatus::unsupported : FatStatus::waiting);
        return;
    }
    if (media.epoch != epoch_) {
        mounted_ = false;
        discard_ = request_.identity != 0;
        epoch_ = media.epoch;
        job_ = Job::mount;
        depth_ = slate_level;
        last_lba_ = media.last_lba;
        started_ = now_us - media.enumeration_us;
        duration_ = mount_us;
        mount_retry_elapsed_us_ = 0;
        root_path_.count = slate_path_.count = projects_path_.count = project_path_.count = 0;
        group_path_.count = bank_path_.count = 0;
        scanned_ = 0;
        child_cluster_ = 0;
        level_ = 0;
        queue_sector(Sector::mount, 0);
    }
    if ((status_ == FatStatus::pending || status_ == FatStatus::bytes || status_ == FatStatus::input) &&
        elapsed(now_us, started_, duration_))
        fail(FatStatus::timeout);
}
void Fat32::queue_sector(Sector sector, uint32_t lba, bool write) {
    write_request_ = write;
    sector_ = sector;
    lba_ = lba;
    status_ = FatStatus::pending;
}
void Fat32::accept(const uint8_t* p) {
    switch (sector_) {
    case Sector::mount: {
        const auto result = volume_.mount_sector(p, last_lba_, lba_, next_);
        if (result == FatStatus::ready) {
            directory_first_[0] = volume_.root;
            return enter_directory(volume_.root);
        }
        if (result != FatStatus::pending) return fail(result);
        return;
    }
    case Sector::link:
        next_ = FatVolume::link(p, cluster_);
        if (!volume_.valid_link(next_)) return fail(FatStatus::damaged);
        // A job follows file links only while it holds no record or stream data.
        if (chain_ == Chain::file) std::memcpy(buffer_, p, sizeof(buffer_));
        return queue_sector(Sector::mirror, lba_ + volume_.fat_sectors);
    case Sector::mirror:
        if (FatVolume::link(p, cluster_) != next_) return fail(FatStatus::damaged);
        if (chain_ == Chain::file) return file_links(p);
        return queue_sector(Sector::directory, volume_.cluster_lba(cluster_));
    case Sector::directory:
        return directory(p);
    case Sector::probe:
        return probe(p);
    case Sector::file:
        return accept_file(p);
    case Sector::stream_data:
        return accept_file(p);
    case Sector::info:
        if (FatVolume::clear_free_hints(buffer_, p)) return queue_sector(Sector::store_info, lba_, true);
        [[fallthrough]];
    case Sector::store_info:
        if (lba_ == volume_.info_lba && volume_.backup_info_lba)
            return queue_sector(Sector::info, volume_.backup_info_lba);
        return queue_sector(Sector::free_fat, volume_.fat_lba(free_cursor_));
    case Sector::free_fat:
    case Sector::tail_fat:
        std::memcpy(buffer_, p, sizeof(buffer_));
        return queue_sector(sector_ == Sector::free_fat ? Sector::free_mirror : Sector::tail_mirror,
                            lba_ + volume_.fat_sectors);
    case Sector::free_mirror:
        return scan_free(p);
    case Sector::tail_mirror:
        if (!bytes_equal(buffer_, p, sizeof(buffer_)) || !FatVolume::terminal(FatVolume::link(p, space_.tail)))
            return fail(FatStatus::damaged);
        FatVolume::set_link(buffer_, space_.tail, new_head_);
        linking_tail_ = true;
        return queue_sector(Sector::store_fat, lba_ - volume_.fat_sectors, true);
    case Sector::store_fat:
        return queue_sector(Sector::store_mirror, lba_ + volume_.fat_sectors, true);
    case Sector::store_mirror:
        if (linking_tail_) return lookup();
        clear_index_ = clear_sector_ = 0;
        return clear_cluster_sector();
    case Sector::clear_data:
        if (++clear_sector_ == volume_.cluster_sectors) {
            clear_sector_ = 0;
            ++clear_index_;
        }
        if (clear_index_ < batch_count_) return clear_cluster_sector();
        if (remaining_) return queue_sector(Sector::free_fat, volume_.fat_lba(free_cursor_));
        return publish_allocation();
    case Sector::read_marker:
        if (!p[0]) return queue_sector(Sector::read_entry, space_.entry_lba);
        std::memcpy(buffer_, p, sizeof(buffer_));
        buffer_[0] = 0;
        return queue_sector(Sector::write_marker, lba_, true);
    case Sector::write_marker:
        return queue_sector(Sector::read_entry, space_.entry_lba);
    case Sector::read_entry:
        return write_entry(p);
    case Sector::write_entry:
        return lookup();
    case Sector::record_data:
        position_ += msc_sector_bytes;
        sector_used_ = 0;
        if (position_ == record_sectors(kind_) * msc_sector_bytes) status_ = FatStatus::written;
        else if (position_ < length_) status_ = FatStatus::input;
        else {
            std::memset(buffer_, 0, sizeof(buffer_));
            queue_sector(Sector::record_data, record_lbas_[position_ / msc_sector_bytes], true);
        }
        return;
    }
}
bool Fat32::directory_cluster(uint32_t cluster) const {
    return root_path_.contains(cluster) || slate_path_.contains(cluster) || projects_path_.contains(cluster) ||
           project_path_.contains(cluster) || group_path_.contains(cluster) || bank_path_.contains(cluster);
}
void Fat32::set_child_name() {
    switch (level_) {
    case 0: std::memcpy(dir_name_, slate_name, short_name_bytes); break;
    case slate_level:
        std::memcpy(dir_name_, waves_job() ? preset::wave_folder : preset::projects_folder, short_name_bytes);
        break;
    case projects_level: folder_name(preset::project_folder_prefix, project_, preset::project_folder_digits, dir_name_); break;
    case project_level:
        folder_name(preset::group_folder_prefix, static_cast<uint8_t>(bank_ / preset::banks_per_group),
                    preset::group_folder_digits, dir_name_);
        break;
    default: folder_name(preset::bank_folder_prefix, bank_, preset::bank_folder_digits, dir_name_); break;
    }
}
bool Fat32::push_directory(uint32_t cluster) {
    switch (level_) {
    case 0: return root_path_.push(cluster, scanned_);
    case slate_level: return slate_path_.push(cluster, scanned_);
    case projects_level: return projects_path_.push(cluster, scanned_);
    case project_level: return project_path_.push(cluster, scanned_);
    case group_level: return group_path_.push(cluster, scanned_);
    default: return bank_path_.push(cluster, scanned_);
    }
}
void Fat32::enter_directory(uint32_t cluster) {
    if (!volume_.contains(cluster) || directory_cluster(cluster)) return fail(FatStatus::damaged);
    chain_ = Chain::directory;
    cluster_ = cluster;
    if (!push_directory(cluster)) return fail(FatStatus::limit);
    sector_index_ = 0;
    queue_sector(Sector::link, volume_.fat_lba(cluster));
}
void Fat32::enter_file(uint32_t cluster) {
    if (!volume_.contains(cluster) || directory_cluster(cluster)) return fail(FatStatus::damaged);
    chain_ = Chain::file;
    cluster_ = cluster;
    queue_sector(Sector::link, volume_.fat_lba(cluster));
}
uint16_t Fat32::chain_limit() const {
    switch (level_) {
    case 0: return root_limit;
    case slate_level: return slate_limit;
    case projects_level: return library_limit;
    case project_level: return project_limit;
    case group_level: return group_limit;
    default: return bank_limit;
    }
}
void Fat32::directory(const uint8_t* p) {
    const uint16_t limit = chain_limit();
    for (uint16_t i = 0; i < entries_per_sector; ++i, p += entry_bytes) {
        ++scanned_;
        if (creating_job() && !space_.entry_lba && (!p[0] || p[0] == deleted)) {
            space_.entry_lba = lba_;
            space_.offset = i * entry_bytes;
            if (!p[0] && i + 1 == entries_per_sector) {
                if (sector_index_ + 1 < volume_.cluster_sectors) space_.following_lba = lba_ + 1;
                else if (!FatVolume::terminal(next_)) {
                    if (directory_cluster(next_)) return fail(FatStatus::damaged);
                    space_.following_lba = volume_.cluster_lba(next_);
                }
            }
        }
        if (!p[0]) return finish_directory();
        if (!visible(p)) continue;
        if (level_ < depth_) {
            if (!volume_.find_directory(p, dir_name_, child_cluster_)) return fail(FatStatus::damaged);
        } else {
            selected_entry(p);
            if (status_ != FatStatus::pending) return;
        }
    }
    if (++sector_index_ == volume_.cluster_sectors) {
        if (FatVolume::terminal(next_)) return finish_directory();
        return enter_directory(next_);
    }
    if (scanned_ >= limit) return fail(FatStatus::limit);
    queue_sector(Sector::directory, volume_.cluster_lba(cluster_) + sector_index_);
}
void Fat32::selected_entry(const uint8_t* entry) {
    if (job_ == Job::scan_banks) return collect_bank_entry(entry);
    if (job_ == Job::scan_waves) return collect_wave_entry(entry);
    if (!name_matches(entry, filename_)) return;
    const uint32_t first = first_cluster(entry);
    const uint32_t size = le32(entry + file_size);
    const bool sized = stream_job() ? size != 0 && size <= wavetable_format::maximum_bank_file_bytes :
                                      size == entry_bytes_;
    if (container_.first || (entry[attributes] & (directory_flag | volume_flag)) || !sized ||
        !volume_.contains(first)) return fail(FatStatus::damaged);
    container_ = {first, (entry[attributes] & read_only_flag) != 0};
    if (stream_job()) length_ = read_end_ = size;
}
void Fat32::finish_directory() {
    if (level_ < depth_ && directory_cluster(child_cluster_)) return fail(FatStatus::damaged);
    if (job_ == Job::mount) {
        mounted_ = true;
        status_ = FatStatus::ready;
        return;
    }
    if (level_ < depth_ && child_cluster_) {
        const uint32_t child = child_cluster_;
        space_ = {};
        scanned_ = 0;
        child_cluster_ = 0;
        directory_first_[++level_] = child;
        set_child_name();
        return enter_directory(child);
    }
    if (job_ == Job::scan_banks && level_ >= depth_) return advance_bank_scan();
    if (!container_.first) {
        if (creating_job()) {
            space_.tail = cluster_;
            if (length_) return start_creation();
            status_ = FatStatus::located;
        } else status_ = job_ == Job::browse || job_ == Job::scan_banks || job_ == Job::scan_waves ? FatStatus::page :
                         FatStatus::missing;
        return;
    }
    const uint16_t slots = kind_ == Kind::config ? 1 : preset::slot_count(kind_) - slot_ + 1;
    probe_count_ = job_ == Job::browse ?
        static_cast<uint8_t>(slots < page_slots ? slots : page_slots) : 1;
    enter_file(container_.first);
}

void Fat32::map_cluster() {
    const uint16_t after = mapped_sectors_ + volume_.cluster_sectors;
    const uint8_t count = job_ == Job::browse ? probe_count_ : static_cast<uint8_t>(record_sectors(kind_));
    const uint16_t stride = job_ == Job::browse ? record_sectors(kind_) : 1;
    const uint16_t first = kind_ == Kind::config ? 0 : (slot_ - 1) * record_sectors(kind_);
    while (map_index_ < count && first + map_index_ * stride < after) {
        record_lbas_[map_index_] = volume_.cluster_lba(cluster_) + (first + map_index_ * stride - mapped_sectors_);
        ++map_index_;
    }
    mapped_sectors_ = after;
    if (FatVolume::terminal(next_) != (after >= total_sectors(kind_))) return fail(FatStatus::damaged);
    if (!FatVolume::terminal(next_)) return enter_file(next_);
    if (job_ == Job::locate) {
        status_ = container_.read_only ? FatStatus::read_only : length_ ? FatStatus::input : FatStatus::located;
        return;
    }
    queue_sector(Sector::probe, record_lbas_[0]);
}
void Fat32::file_links(const uint8_t* mirror) {
    const uint32_t fat_lba = lba_ - volume_.fat_sectors;
    for (uint8_t link = 0;; ++link) {
        if (stream_job()) stream_cluster();
        else map_cluster();
        if (link == links_per_step || status_ != FatStatus::pending || sector_ != Sector::link || lba_ != fat_lba) return;
        next_ = FatVolume::link(buffer_, cluster_);
        if (!volume_.valid_link(next_) || FatVolume::link(mirror, cluster_) != next_) return fail(FatStatus::damaged);
    }
}
void Fat32::stream_cluster() {
    const uint32_t after = uint32_t{mapped_sectors_} + volume_.cluster_sectors;
    mapped_sectors_ = static_cast<uint16_t>(after);
    if (FatVolume::terminal(next_) != (after * msc_sector_bytes >= length_)) return fail(FatStatus::damaged);
    stream_lba_ = volume_.cluster_lba(cluster_);
    advance_stream();
}
void Fat32::advance_stream() {
    const uint32_t sector = position_ / msc_sector_bytes;
    if (position_ < read_end_ && sector < mapped_sectors_)
        return queue_sector(Sector::stream_data, stream_lba_ + sector % volume_.cluster_sectors);
    if (!FatVolume::terminal(next_)) return enter_file(next_);
    status_ = FatStatus::end;
}
FatStatus Fat32::seek(FatHandle handle, uint32_t offset, uint32_t bytes) {
    if (!current(handle)) return FatStatus::stale;
    if (!stream_job() || request_.identity || (status_ != FatStatus::bytes && status_ != FatStatus::pending))
        return FatStatus::busy;
    if (!bytes || offset < position_ || offset > length_ || bytes > length_ - offset) return FatStatus::range;
    const bool buffered = status_ == FatStatus::bytes && offset / msc_sector_bytes == position_ / msc_sector_bytes;
    position_ = offset;
    read_end_ = offset + bytes;
    if (buffered) set_available();
    else if (status_ == FatStatus::bytes || sector_ == Sector::stream_data) advance_stream();
    return status_;
}
void Fat32::probe(const uint8_t* bytes) {
    const auto length = preset::local_record_bytes(kind_, bytes);
    if (job_ == Job::browse) {
        if (length) page_.occupied |= static_cast<uint16_t>(1u << probe_index_);
        if (++probe_index_ < probe_count_) return queue_sector(Sector::probe, record_lbas_[probe_index_]);
        status_ = FatStatus::page;
        return;
    }
    length_ = read_end_ = length;
    if (length_) accept_file(bytes);
    else status_ = FatStatus::missing;
}
void Fat32::accept_file(const uint8_t* bytes) {
    std::memcpy(buffer_, bytes, sizeof(buffer_));
    set_available();
    status_ = FatStatus::bytes;
}
void Fat32::set_available() {
    const uint32_t room = msc_sector_bytes - position_ % msc_sector_bytes, remaining = read_end_ - position_;
    available_ = static_cast<uint16_t>(remaining < room ? remaining : room);
}
void Fat32::fetch_file() {
    if (stream_job()) return advance_stream();
    if (position_ < read_end_) return queue_sector(Sector::file, record_lbas_[position_ / msc_sector_bytes]);
    status_ = FatStatus::end;
}
uint16_t Fat32::read(FatHandle handle, uint8_t* destination, uint16_t capacity) {
    if (!current(handle) || status_ != FatStatus::bytes || !capacity || !destination) return 0;
    const uint16_t count = capacity < available_ ? capacity : available_;
    std::memcpy(destination, buffer_ + position_ % msc_sector_bytes, count);
    position_ += count;
    available_ -= count;
    if (!available_) fetch_file();
    return count;
}

FatStatus Fat32::begin_write(FatHandle handle, uint16_t bytes) {
    if (!current(handle)) return FatStatus::stale;
    if (job_ != Job::locate || status_ != FatStatus::located) return FatStatus::busy;
    if (!bytes || bytes > preset::local_max_bytes(kind_)) return FatStatus::range;
    length_ = bytes;
    position_ = sector_used_ = 0;
    if (!container_.first) start_creation();
    else status_ = FatStatus::input;
    return status_;
}

FatStatus Fat32::clear_pattern_record(FatHandle handle) {
    if (!current(handle)) return FatStatus::stale;
    if (job_ != Job::locate || status_ != FatStatus::located || !preset::pattern_kind(kind_) ||
        record_lbas_[0] == 0) return FatStatus::busy;
    length_ = msc_sector_bytes;
    position_ = sector_used_ = 0;
    std::memset(buffer_, 0, sizeof(buffer_));
    queue_sector(Sector::record_data, record_lbas_[0], true);
    return FatStatus::pending;
}

uint8_t* Fat32::write_span(FatHandle handle, uint16_t& bytes) {
    bytes = 0;
    if (!current(handle) || status_ != FatStatus::input) return nullptr;
    const uint32_t left = length_ - position_ - sector_used_;
    const uint16_t room = msc_sector_bytes - sector_used_;
    bytes = left < room ? static_cast<uint16_t>(left) : room;
    return buffer_ + sector_used_;
}

void Fat32::advance_write(FatHandle handle, uint16_t bytes) {
    uint16_t room;
    if (!write_span(handle, room) || !bytes || bytes > room) return;
    sector_used_ += bytes;
    if (sector_used_ < msc_sector_bytes && position_ + sector_used_ < length_) return;
    std::memset(buffer_ + sector_used_, 0, msc_sector_bytes - sector_used_);
    queue_sector(Sector::record_data, record_lbas_[position_ / msc_sector_bytes], true);
}

uint16_t Fat32::file_clusters() const {
    const uint32_t cluster_bytes = uint32_t{volume_.cluster_sectors} * msc_sector_bytes;
    return static_cast<uint16_t>((entry_bytes_ + cluster_bytes - 1) / cluster_bytes);
}

// The first creation of a job counts the free clusters of every missing folder, directory extension and the file
// before any FAT changes, so a full medium never leaves empty folders. Later creations of the job continue
// allocating where the previous one stopped.
void Fat32::start_creation() {
    if (!space_.entry_lba && scanned_ >= chain_limit()) return fail(FatStatus::limit);
    creation_ = !space_.entry_lba ? Creation::extend : level_ < depth_ ? Creation::directory :
        Creation::file;
    needed_ = creation_ == Creation::file ? file_clusters() : 1;
    new_head_ = FatVolume::end_link;
    linking_tail_ = false;
    allocating_ = prechecked_;
    if (prechecked_) remaining_ = needed_;
    else {
        remaining_ = static_cast<uint16_t>((depth_ - level_) + (space_.entry_lba ? 0 : 1) + file_clusters());
        first_free_ = 0;
        free_cursor_ = FatVolume::first_cluster;
    }
    queue_sector(Sector::free_fat, volume_.fat_lba(free_cursor_));
}

void Fat32::scan_free(const uint8_t* mirror) {
    if (!bytes_equal(buffer_, mirror, sizeof(buffer_))) return fail(FatStatus::damaged);
    constexpr auto entries = FatVolume::fat_entries_per_sector;
    batch_base_ = free_cursor_ - free_cursor_ % entries;
    batch_count_ = 0;
    while (remaining_ && batch_count_ < allocations_per_step && volume_.contains(free_cursor_) &&
           free_cursor_ - batch_base_ < entries) {
        const uint32_t cluster = free_cursor_++;
        if (FatVolume::link(buffer_, cluster)) continue;
        --remaining_;
        if (!first_free_) first_free_ = cluster;
        if (allocating_) {
            free_indices_[batch_count_++] = static_cast<uint8_t>(cluster - batch_base_);
            FatVolume::set_link(buffer_, cluster, new_head_);
            new_head_ = cluster;
        }
    }
    if (!remaining_ && !allocating_) {
        allocating_ = prechecked_ = true;
        remaining_ = needed_;
        free_cursor_ = first_free_;
        if (volume_.info_lba) return queue_sector(Sector::info, volume_.info_lba);
    } else if (remaining_ && !volume_.contains(free_cursor_)) return fail(FatStatus::full);
    if (batch_count_) return queue_sector(Sector::store_fat, volume_.fat_lba(batch_base_), true);
    queue_sector(Sector::free_fat, volume_.fat_lba(free_cursor_));
}

void Fat32::clear_cluster_sector() {
    std::memset(buffer_, 0, sizeof(buffer_));
    if (creation_ == Creation::directory && !clear_sector_) {
        std::memcpy(buffer_, ".          ", short_name_bytes);
        buffer_[attributes] = directory_flag;
        set_first_cluster(buffer_, new_head_);
        std::memcpy(buffer_ + entry_bytes, "..         ", short_name_bytes);
        buffer_[entry_bytes + attributes] = directory_flag;
        set_first_cluster(buffer_ + entry_bytes, level_ == 0 ? 0 : directory_first_[level_]);
    }
    const uint32_t cluster = batch_base_ + free_indices_[clear_index_];
    queue_sector(Sector::clear_data, volume_.cluster_lba(cluster) + clear_sector_, true);
}

void Fat32::publish_allocation() {
    if (creation_ == Creation::extend) return queue_sector(Sector::tail_fat, volume_.fat_lba(space_.tail));
    if (space_.following_lba) return queue_sector(Sector::read_marker, space_.following_lba);
    queue_sector(Sector::read_entry, space_.entry_lba);
}

void Fat32::write_entry(const uint8_t* bytes) {
    std::memcpy(buffer_, bytes, sizeof(buffer_));
    auto* entry = buffer_ + space_.offset;
    if (entry[0] && entry[0] != deleted) return fail(FatStatus::damaged);
    if (!entry[0] && space_.offset + entry_bytes < msc_sector_bytes) entry[entry_bytes] = 0;
    std::memset(entry, 0, entry_bytes);
    const bool directory = creation_ == Creation::directory;
    std::memcpy(entry, directory ? dir_name_ : filename_, short_name_bytes);
    entry[attributes] = directory ? directory_flag : archive_flag;
    set_first_cluster(entry, new_head_);
    if (!directory) {
        store_le32(entry + file_size, entry_bytes_);
        created_ = true;
    }
    queue_sector(Sector::write_entry, space_.entry_lba, true);
}

void Fat32::collect_bank_entry(const uint8_t* entry) {
    uint8_t number;
    if (level_ == project_level) {
        if (!folder_number(entry, preset::group_folder_prefix, preset::group_folder_digits, number) ||
            number >= group_count) return;
        if (folders_.groups[number] ||
            !volume_.find_directory(entry, reinterpret_cast<const char*>(entry), folders_.groups[number]))
            return fail(FatStatus::damaged);
    } else if (level_ == group_level) {
        if (!folder_number(entry, preset::bank_folder_prefix, preset::bank_folder_digits, number) ||
            number / preset::banks_per_group != group_index_) return;
        auto& folder = folders_.banks[number % preset::banks_per_group];
        if (folder || !volume_.find_directory(entry, reinterpret_cast<const char*>(entry), folder))
            return fail(FatStatus::damaged);
    } else if (name_matches(entry, filename_) && !(entry[attributes] & (directory_flag | volume_flag)) &&
               le32(entry + file_size) == entry_bytes_ && volume_.contains(first_cluster(entry))) {
        const uint8_t bank = static_cast<uint8_t>(group_index_ * preset::banks_per_group + bank_index_);
        if (banks_) {
            auto& bits = banks_[bank / CHAR_BIT];
            const auto bit = static_cast<uint8_t>(1u << bank % CHAR_BIT);
            if (bits & bit) return fail(FatStatus::damaged);
            bits |= bit;
        } else {
            status_ = FatStatus::page;
        }
        ++page_.occupied;
    }
}

void Fat32::collect_wave_entry(const uint8_t* entry) {
    if (!bytes_equal(entry + base_name_bytes, reinterpret_cast<const uint8_t*>(preset::wave_file_extension),
                     extension_bytes)) return;
    uint8_t name[short_name_bytes];
    std::memcpy(name, entry, base_name_bytes);
    std::memset(name + base_name_bytes, ' ', extension_bytes);
    uint8_t number;
    if (!folder_number(name, preset::wave_file_prefix, preset::wave_file_digits, number)) return;
    auto& bits = banks_[number / CHAR_BIT];
    const auto bit = static_cast<uint8_t>(1u << number % CHAR_BIT);
    if (bits & bit) return fail(FatStatus::damaged);
    bits |= bit;
    ++page_.occupied;
}

void Fat32::enter_scan_directory(uint8_t level, uint32_t cluster) {
    level_ = level;
    scanned_ = 0;
    child_cluster_ = 0;
    (level == group_level ? group_path_.count : bank_path_.count) = 0;
    enter_directory(cluster);
}

void Fat32::advance_bank_scan() {
    if (level_ == bank_level) {
        ++bank_index_;
        level_ = group_level;
    }
    if (level_ == group_level) {
        while (bank_index_ < preset::banks_per_group && !folders_.banks[bank_index_]) ++bank_index_;
        if (bank_index_ < preset::banks_per_group) return enter_scan_directory(bank_level, folders_.banks[bank_index_]);
        ++group_index_;
    }
    while (group_index_ < group_count && !folders_.groups[group_index_]) ++group_index_;
    if (group_index_ == group_count) {
        status_ = FatStatus::page;
        return;
    }
    bank_index_ = 0;
    std::memset(folders_.banks, 0, sizeof(folders_.banks));
    enter_scan_directory(group_level, folders_.groups[group_index_]);
}
}
