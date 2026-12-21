/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "fat32_volume.h"
#include <climits>
#include <cstring>

namespace slate {
namespace {
constexpr uint16_t signature_offset = 510, signature = 0xaa55;
constexpr uint16_t partition_offset = 446, partition_bytes = 16, primary_entries = 4;
constexpr uint8_t type_offset = 4, start_offset = 8, length_offset = 12, active_flag = 0x80;
constexpr uint8_t fat32_chs = 0x0b, fat32_lba = 0x0c;
constexpr uint8_t sector_size_offset = 11, cluster_size_offset = 13, reserved_offset = 14;
constexpr uint8_t fat_count_offset = 16, root_entries_offset = 17, small_total_offset = 19;
constexpr uint8_t descriptor_offset = 21, small_fat_offset = 22, hidden_offset = 28;
constexpr uint8_t total_offset = 32, fat_size_offset = 36, flags_offset = 40, version_offset = 42;
constexpr uint8_t root_offset = 44, info_offset = 48, backup_offset = 50;
constexpr uint8_t fat_copies = 2, max_cluster_sectors = 64, fixed_media_min = 0xf8, removable_media = 0xf0;
constexpr uint16_t active_index_mask = 0x000f;
constexpr uint32_t fat32_min_clusters = 65525, reserved_cluster = 0x0ffffff0;
constexpr uint32_t link_mask = 0x0fffffff, end_min = 0x0ffffff8, status_bits = 0x0c000000;
constexpr uint32_t reserved_status_entry = 1;

bool reserved_pointer(uint16_t pointer, uint16_t reserved) {
    return pointer == UINT16_MAX || pointer < reserved;
}
}
namespace fat {
constexpr uint8_t cluster_high = 20, cluster_low = 26;
constexpr uint8_t long_name = 0x0f;

bool visible(const uint8_t* entry) {
    return entry[0] && entry[0] != deleted && entry[attributes] != long_name && entry[attributes] != volume_flag;
}
bool name_matches(const uint8_t* entry, const char* name) {
    for (uint8_t i = 0; i < short_name_bytes; ++i) if (entry[i] != name[i]) return false;
    return true;
}
uint32_t first_cluster(const uint8_t* entry) {
    return (uint32_t{le16(entry + cluster_high)} << (sizeof(uint16_t) * CHAR_BIT)) |
        le16(entry + cluster_low);
}
void set_first_cluster(uint8_t* entry, uint32_t cluster) {
    store_le16(entry + cluster_high, static_cast<uint16_t>(cluster >> (sizeof(uint16_t) * CHAR_BIT)));
    store_le16(entry + cluster_low, static_cast<uint16_t>(cluster));
}
}
FatStatus FatVolume::mount_sector(const uint8_t* sector, uint32_t last_lba, uint32_t& lba,
                                  uint32_t& reserved_link) {
    if (!lba) {
        partition = 0;
        sectors = last_lba + 1;
        if (boot_sector(sector)) lba = fat;
        else if (partition_table(sector, last_lba)) lba = partition;
        else return FatStatus::unsupported;
    } else if (lba == partition) {
        if (!boot_sector(sector)) return FatStatus::unsupported;
        lba = fat;
    } else {
        if (!reserved_entries(sector)) return FatStatus::damaged;
        const uint32_t value = link(sector, reserved_status_entry);
        if (lba != fat) return value == reserved_link ? FatStatus::ready : FatStatus::damaged;
        reserved_link = value;
        lba += fat_sectors;
    }
    return FatStatus::pending;
}
bool FatVolume::partition_table(const uint8_t* sector, uint32_t last_lba) {
    if (le16(sector + signature_offset) != signature) return false;
    const auto* entry = sector + partition_offset;
    if ((entry[0] != 0 && entry[0] != active_flag) ||
        (entry[type_offset] != fat32_chs && entry[type_offset] != fat32_lba)) return false;
    partition = le32(entry + start_offset);
    sectors = le32(entry + length_offset);
    for (uint16_t i = partition_bytes; i < primary_entries * partition_bytes; ++i)
        if (entry[i] != 0) return false;
    return partition != 0 && partition <= last_lba && sectors != 0 && sectors - 1 <= last_lba - partition;
}
bool FatVolume::boot_sector(const uint8_t* p) {
    cluster_sectors = p[cluster_size_offset];
    const uint16_t reserved = le16(p + reserved_offset);
    const uint32_t total = le32(p + total_offset);
    fat_sectors = le32(p + fat_size_offset);
    media_descriptor = p[descriptor_offset];
    if (le16(p + signature_offset) != signature || le16(p + sector_size_offset) != msc_sector_bytes ||
        !cluster_sectors || cluster_sectors > max_cluster_sectors || (cluster_sectors & (cluster_sectors - 1)) ||
        !reserved || p[fat_count_offset] != fat_copies || le16(p + root_entries_offset) ||
        le16(p + small_total_offset) || le16(p + small_fat_offset) || (le16(p + flags_offset) & ~active_index_mask) ||
        le16(p + version_offset) || (le32(p + hidden_offset) && le32(p + hidden_offset) != partition) ||
        (media_descriptor < fixed_media_min && media_descriptor != removable_media) ||
        !reserved_pointer(le16(p + info_offset), reserved) || !reserved_pointer(le16(p + backup_offset), reserved) ||
        total > sectors || total <= reserved || !fat_sectors || fat_sectors > (total - reserved - 1) / fat_copies)
        return false;
    const uint32_t data_offset = reserved + fat_sectors * fat_copies;
    clusters = (total - data_offset) / cluster_sectors;
    root = le32(p + root_offset);
    if (clusters < fat32_min_clusters || clusters >= reserved_cluster - 1 ||
        (clusters + 1) / fat_entries_per_sector >= fat_sectors || !contains(root)) return false;
    fat = partition + reserved;
    data = partition + data_offset;
    const uint16_t info = le16(p + info_offset);
    const uint16_t backup = le16(p + backup_offset);
    info_lba = info && info < reserved && info != backup ? partition + info : 0;
    backup_info_lba = info_lba && backup && uint32_t{backup} + info < reserved ? info_lba + backup : 0;
    return true;
}
bool FatVolume::clear_free_hints(uint8_t* buffer, const uint8_t* p) {
    constexpr uint32_t lead_signature = 0x41615252, structure_signature = 0x61417272, trail_signature = 0xaa550000;
    constexpr uint16_t structure_offset = 484, free_count = 488, next_free = 492, trail_offset = 508;
    if (le32(p) != lead_signature || le32(p + structure_offset) != structure_signature ||
        le32(p + trail_offset) != trail_signature ||
        (le32(p + free_count) == UINT32_MAX && le32(p + next_free) == UINT32_MAX)) return false;
    std::memcpy(buffer, p, msc_sector_bytes);
    store_le32(buffer + free_count, UINT32_MAX);
    store_le32(buffer + next_free, UINT32_MAX);
    return true;
}
bool FatVolume::contains(uint32_t cluster) const {
    return cluster >= first_cluster && cluster - first_cluster < clusters;
}
uint32_t FatVolume::cluster_lba(uint32_t cluster) const {
    return data + (cluster - first_cluster) * cluster_sectors;
}
uint32_t FatVolume::fat_lba(uint32_t cluster) const { return fat + cluster / fat_entries_per_sector; }
uint32_t FatVolume::link(const uint8_t* sector, uint32_t cluster) {
    return le32(sector + (cluster % fat_entries_per_sector) * sizeof(uint32_t)) & link_mask;
}
bool FatVolume::valid_link(uint32_t next) const { return terminal(next) || contains(next); }
bool FatVolume::find_directory(const uint8_t* entry, const char* name, uint32_t& cluster) const {
    using namespace fat;
    if (!name_matches(entry, name)) return true;
    if (cluster || (entry[attributes] & (directory_flag | volume_flag)) != directory_flag ||
        le32(entry + file_size)) return false;
    cluster = fat::first_cluster(entry);
    return contains(cluster);
}
void FatVolume::set_link(uint8_t* sector, uint32_t cluster, uint32_t value) {
    auto* entry = sector + (cluster % fat_entries_per_sector) * sizeof(uint32_t);
    store_le32(entry, (le32(entry) & ~link_mask) | value);
}
bool FatVolume::reserved_entries(const uint8_t* sector) const {
    constexpr uint32_t descriptor_mask = UINT8_MAX;
    return link(sector, 0) == ((link_mask & ~descriptor_mask) | media_descriptor) &&
        (link(sector, reserved_status_entry) | status_bits) == link_mask;
}
bool FatVolume::terminal(uint32_t value) { return value >= end_min; }
}
