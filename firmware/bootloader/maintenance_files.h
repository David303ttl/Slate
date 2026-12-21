/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MAINTENANCE_FILES_H
#define SLATE_MAINTENANCE_FILES_H
#include "byte_reader.h"
#include "fat32_volume.h"

namespace slate {
struct MaintenanceMedia {
    void* context;
    bool (*read_sector)(void*, uint32_t lba, uint8_t* sector);
    bool (*current)(void*);
};
// One mounted, read-only volume. The caller fences all I/O to the same attachment.
class MaintenanceFiles {
public:
    static constexpr uint8_t slots = 32, name_bytes = fat::short_name_bytes + 1;
    static void display_name(uint8_t slot, char (&name)[name_bytes + 1]);
    bool mount(MaintenanceMedia media, uint32_t last_lba);
    bool browse();
    uint32_t occupied() const { return occupied_; }
    bool open(uint8_t slot);
    bool current() const { return media_.current(media_.context); }
    uint32_t length() const { return selected_.bytes; }
    void rewind();
    ByteReader reader();

private:
    enum class Directory { root, firmware };
    struct File { uint32_t first, bytes; };
    MaintenanceMedia media_;
    FatVolume volume_;
    fat::DirectoryPath<fat::root_limit> root_;
    fat::DirectoryPath<fat::slate_limit> slate_;
    File files_[slots], selected_;
    uint32_t occupied_, slate_cluster_, cluster_bytes_;
    uint32_t cluster_, cluster_index_, next_, cached_lba_;
    uint8_t sector_[msc_sector_bytes];

    bool link(uint32_t cluster, uint32_t& next);
    bool scan(Directory directory);
    bool entry(Directory directory, const uint8_t* bytes);
    bool read(uint32_t offset, uint8_t* destination, uint32_t count);
};
}
#endif
