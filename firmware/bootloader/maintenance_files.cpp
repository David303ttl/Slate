/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "maintenance_files.h"
#include "bytes_equal.h"
#include "decimal_text.h"
#include "memory_layout.h"
#include "application_format.h"
#include <algorithm>
#include <climits>
#include <cstring>

namespace slate {
namespace {
using namespace fat;
constexpr char firmware_name[] = "FW0000";
constexpr char firmware_extension[] = "BIN";
constexpr uint8_t tens = sizeof(firmware_name) - 1, units = tens + 1, extension = units + 1;
constexpr uint8_t slot_digits = units + 1 - tens;
static_assert(MaintenanceFiles::slots == sizeof(uint32_t) * CHAR_BIT, "firmware slot mask");
static_assert(extension + sizeof(firmware_extension) == MaintenanceFiles::name_bytes, "firmware slot name");
uint8_t file_slot(const uint8_t* p) {
    uint32_t slot = 0;
    if (!bytes_equal(p, reinterpret_cast<const uint8_t*>(firmware_name), tens) ||
        !bytes_equal(p + extension, reinterpret_cast<const uint8_t*>(firmware_extension), sizeof(firmware_extension) - 1) ||
        !read_decimal_digits(p + tens, slot_digits, slot)) return 0;
    return slot <= MaintenanceFiles::slots ? static_cast<uint8_t>(slot) : 0;
}
}
void MaintenanceFiles::display_name(uint8_t slot, char (&name)[name_bytes + 1]) {
    std::memcpy(name, firmware_name, tens);
    write_decimal_digits(name + tens, slot_digits, slot);
    name[extension] = '.';
    std::memcpy(name + extension + 1, firmware_extension, sizeof(firmware_extension));
}
bool MaintenanceFiles::mount(MaintenanceMedia media, uint32_t last_lba) {
    media_ = media;
    occupied_ = slate_cluster_ = 0;
    selected_ = {};
    root_.count = slate_.count = 0;
    uint32_t lba = 0, reserved_link = 0;
    FatStatus result;
    do {
        if (!media_.read_sector(media_.context, lba, sector_)) return false;
        result = volume_.mount_sector(sector_, last_lba, lba, reserved_link);
    } while (result == FatStatus::pending);
    if (result != FatStatus::ready) return false;
    cluster_bytes_ = uint32_t{volume_.cluster_sectors} * msc_sector_bytes;
    return scan(Directory::root) && !root_.contains(slate_cluster_);
}
bool MaintenanceFiles::browse() {
    occupied_ = 0;
    slate_.count = 0;
    if (slate_cluster_ && !scan(Directory::firmware)) {
        occupied_ = 0;
        return false;
    }
    return true;
}
bool MaintenanceFiles::link(uint32_t cluster, uint32_t& next) {
    if (!volume_.contains(cluster)) return false;
    const uint32_t lba = volume_.fat_lba(cluster);
    if (!media_.read_sector(media_.context, lba, sector_)) return false;
    next = FatVolume::link(sector_, cluster);
    return volume_.valid_link(next) && media_.read_sector(media_.context, lba + volume_.fat_sectors, sector_) &&
        FatVolume::link(sector_, cluster) == next;
}
bool MaintenanceFiles::scan(Directory directory) {
    const bool root = directory == Directory::root;
    uint32_t cluster = root ? volume_.root : slate_cluster_;
    const uint16_t limit = root ? root_limit : slate_limit;
    uint16_t scanned = 0;
    do {
        uint32_t next;
        if (scanned == limit || root_.contains(cluster) || slate_.contains(cluster) || !link(cluster, next) ||
            !(root ? root_.push(cluster, scanned) : slate_.push(cluster, scanned))) return false;
        for (uint8_t sector = 0; sector < volume_.cluster_sectors; ++sector) {
            if (scanned == limit || !media_.read_sector(media_.context, volume_.cluster_lba(cluster) + sector, sector_))
                return false;
            for (uint16_t offset = 0; offset < msc_sector_bytes; offset += entry_bytes) {
                const auto* p = sector_ + offset;
                ++scanned;
                if (!p[0]) return true;
                if (visible(p) && !entry(directory, p)) return false;
            }
        }
        cluster = next;
    } while (!FatVolume::terminal(cluster));
    return true;
}
bool MaintenanceFiles::entry(Directory directory, const uint8_t* p) {
    if (directory == Directory::root) return volume_.find_directory(p, slate_name, slate_cluster_);
    if (p[attributes] & (directory_flag | volume_flag)) return true;
    const uint8_t slot = file_slot(p);
    if (!slot) return true;
    const uint32_t bit = uint32_t{1} << (slot - 1);
    if (occupied_ & bit) return false;
    occupied_ |= bit;
    files_[slot - 1] = {first_cluster(p), le32(p + file_size)};
    return true;
}
bool MaintenanceFiles::open(uint8_t slot) {
    selected_ = {};
    if (!slot || slot > slots || !(occupied_ & (uint32_t{1} << (slot - 1)))) return false;
    const auto file = files_[slot - 1];
    if (file.bytes <= SLATE_APPLICATION_EXECUTABLE_MIN_OFFSET_BYTES ||
        file.bytes > SLATE_LAYOUT_FLASH_APPLICATION_SIZE_BYTES || file.bytes % SLATE_APPLICATION_IMAGE_ALIGNMENT_BYTES)
        return false;
    selected_ = file;
    rewind();
    return true;
}
ByteReader MaintenanceFiles::reader() {
    return {this, [](void* context, uint32_t offset, uint8_t* bytes, uint32_t count) {
        return static_cast<MaintenanceFiles*>(context)->read(offset, bytes, count);
    }};
}
void MaintenanceFiles::rewind() {
    cluster_ = selected_.first;
    cluster_index_ = next_ = 0;
    cached_lba_ = 0;
}
bool MaintenanceFiles::read(uint32_t offset, uint8_t* destination, uint32_t count) {
    if (!current() || offset > selected_.bytes || count > selected_.bytes - offset) return false;
    if (!count) return true;
    if (offset / cluster_bytes_ < cluster_index_) rewind();
    while (count) {
        if (!next_) {
            cached_lba_ = 0;
            uint32_t next;
            if (root_.contains(cluster_) || slate_.contains(cluster_) || !link(cluster_, next) ||
                FatVolume::terminal(next) != (cluster_index_ == (selected_.bytes - 1) / cluster_bytes_))
                return false;
            next_ = next;
        }
        if (offset / cluster_bytes_ > cluster_index_) {
            cluster_ = next_;
            next_ = 0;
            ++cluster_index_;
            continue;
        }
        const uint32_t lba = volume_.cluster_lba(cluster_) + (offset % cluster_bytes_) / msc_sector_bytes;
        if (lba != cached_lba_) {
            if (!media_.read_sector(media_.context, lba, sector_)) return false;
            cached_lba_ = lba;
        }
        const uint32_t within = offset % msc_sector_bytes;
        const uint32_t bytes = std::min(count, msc_sector_bytes - within);
        std::memcpy(destination, sector_ + within, bytes);
        offset += bytes;
        destination += bytes;
        count -= bytes;
    }
    return true;
}
}
