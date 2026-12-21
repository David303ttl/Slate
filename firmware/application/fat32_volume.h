/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FAT32_VOLUME_H
#define SLATE_FAT32_VOLUME_H

#include "byte_order.h"
#include "usb_msc.h"
#include "storage_status.h"
#include "time_units.h"

namespace slate {
namespace fat {
constexpr uint32_t mount_us = 3 * SLATE_MICROSECONDS_PER_SECOND;
constexpr uint32_t job_duration_us = 10 * SLATE_MICROSECONDS_PER_SECOND;
constexpr uint8_t base_name_bytes = 8, extension_bytes = 3, short_name_bytes = base_name_bytes + extension_bytes;
constexpr uint8_t attributes = 11, file_size = 28;
constexpr uint8_t directory_flag = 0x10, volume_flag = 0x08, deleted = 0xe5;
constexpr uint16_t entry_bytes = 32, entries_per_sector = msc_sector_bytes / entry_bytes;
constexpr uint16_t root_limit = 512, slate_limit = 64, library_limit = 512, project_limit = 64, group_limit = 32,
                   bank_limit = 32;
constexpr char slate_name[] = "SLATE      ";
template<uint16_t Entries>
struct DirectoryPath {
    uint32_t clusters[Entries / entries_per_sector];
    uint8_t count;
    bool contains(uint32_t cluster) const {
        for (uint8_t i = 0; i < count; ++i) if (clusters[i] == cluster) return true;
        return false;
    }
    bool push(uint32_t cluster, uint16_t scanned) {
        if (scanned >= Entries) return false;
        clusters[count++] = cluster;
        return true;
    }
};
bool visible(const uint8_t* entry);
bool name_matches(const uint8_t* entry, const char* name);
uint32_t first_cluster(const uint8_t* entry);
void set_first_cluster(uint8_t* entry, uint32_t cluster);
}
struct FatVolume {
    static constexpr uint32_t first_cluster = 2, fat_entries_per_sector = msc_sector_bytes / sizeof(uint32_t);
    static constexpr uint32_t end_link = 0x0fffffff;
    uint32_t partition, sectors, fat, fat_sectors, data, clusters, root;
    uint8_t cluster_sectors, media_descriptor;
    uint32_t info_lba, backup_info_lba;
    FatStatus mount_sector(const uint8_t* sector, uint32_t last_lba, uint32_t& lba, uint32_t& reserved_link);
    bool partition_table(const uint8_t* sector, uint32_t last_lba);
    bool boot_sector(const uint8_t* sector);
    static bool clear_free_hints(uint8_t* buffer, const uint8_t* sector);
    bool contains(uint32_t cluster) const;
    uint32_t cluster_lba(uint32_t cluster) const;
    uint32_t fat_lba(uint32_t cluster) const;
    static uint32_t link(const uint8_t* sector, uint32_t cluster);
    bool valid_link(uint32_t next) const;
    bool find_directory(const uint8_t* entry, const char* name, uint32_t& cluster) const;
    static void set_link(uint8_t* sector, uint32_t cluster, uint32_t value);
    static bool terminal(uint32_t link);
private:
    bool reserved_entries(const uint8_t* sector) const;
};
}
#endif
