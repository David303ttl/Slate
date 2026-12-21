/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_USB_DRIVE_H
#define SLATE_USB_DRIVE_H
#include "usb_msc.h"
namespace slate {
class UsbDrive {
public:
    enum class Connection { waiting, connected, failed };
    Connection step(UsbMsc& key, uint32_t now_us);
    bool ready_to_leave(UsbMsc& key, uint32_t elapsed_us);
private:
    enum class Phase { command, read, send, receive, write, short_packet, discard, status, reset };
    static constexpr uint32_t group_bytes = uint32_t(msc_sector_bytes) * msc_group_blocks_max;
    // The key fills one group buffer while the PC side drains or fills the other.
    static constexpr uint32_t group_buffers = 2;
    Connection connection_{};
    Phase phase_{};
    SectorRequest request_{};
    uint32_t epoch_{}, medium_{}, tag_{}, residue_{}, wire_left_{}, lba_{};
    // Read: sent_ sectors went to the PC, done_ arrived from the key, issued_ were requested from it.
    uint16_t blocks_{}, offset_{}, length_{}, group_{}, sent_{}, done_{}, issued_{};
    uint8_t result_{}, sense_key_{}, asc_{};
    bool input_{}, ejected_{}, prevent_{};
    bool second_write_buffer_{};
    uint8_t buffer_[group_buffers][group_bytes]{};
    uint8_t* write_buffer() { return buffer_[second_write_buffer_]; }
    uint8_t* block(uint16_t index) {
        return buffer_[(index / msc_group_blocks_max) % group_buffers] + (index % msc_group_blocks_max) * msc_sector_bytes;
    }
    void settle(UsbMsc& key);
    void transfer(UsbMsc& key, uint32_t now_us);
    void command(const uint8_t* wrapper, MscStatus media);
    void fail(uint8_t sense, uint8_t code);
    void response(uint16_t length, uint16_t allocation);
    void finish_data();
};
}
#endif
