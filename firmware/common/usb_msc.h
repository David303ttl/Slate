/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_USB_MSC_H
#define SLATE_USB_MSC_H
#include "usb_host_port.h"

namespace slate {
constexpr uint16_t msc_sector_bytes = 512;
constexpr uint8_t msc_group_blocks_max = 64;
enum class MediaState : uint8_t { absent, enumerating, ready, recovering, rejected };
enum class SectorStatus : uint8_t {
    pending, ok, absent, busy, range, stale, removed, timeout, media, transport, read_only
};
struct SectorRequest {
    uint32_t epoch;
    uint32_t identity;
};
struct SectorResult {
    SectorStatus status;
    const uint8_t* bytes;
    uint32_t elapsed_us;
};
struct MscStatus {
    MediaState state;
    uint32_t epoch;
    uint32_t last_lba;
    uint32_t enumeration_us;
    uint16_t vendor;
    uint16_t product;
    bool attached;
};

class UsbMsc {
public:
    void step(uint32_t now_us);
    MscStatus status() const;
    SectorStatus read(uint32_t epoch, uint32_t lba, uint32_t now_us, SectorRequest& request);
    // Reads up to msc_group_blocks_max blocks through one command directly into `destination`,
    // which stays owned by the request until it completes. streamed_blocks reports the received prefix.
    SectorStatus read_group(uint32_t epoch, uint32_t lba, uint8_t* destination, uint16_t blocks,
                            uint32_t now_us, SectorRequest& request);
    uint16_t streamed_blocks(SectorRequest request) const;
    SectorStatus write(uint32_t epoch, uint32_t lba, const uint8_t* bytes, uint32_t now_us,
                       SectorRequest& request, uint16_t blocks = 1);
    // Successful read data is valid until the next service step or command submission.
    SectorResult take(SectorRequest request);

private:
    static constexpr uint8_t setup_bytes = 8;
    static constexpr uint8_t cbw_bytes = 31;
    enum class State : uint8_t {
        detached, debounce, reset_hold, reset_wait, control, descriptors, bulk,
        media_wait, mounted, quiesce, rejected
    };
    enum class Work : uint8_t {
        device_prefix, device, address, config_prefix, config, configure, lun,
        inquiry, ready, sense, capacity, read, write, reset,
        reset_clear_in, reset_clear_out
    };
    enum class Phase : uint8_t { setup, control_data, control_status, cbw, data, csw };

    State state_{};
    Work work_{};
    Work sensed_{};
    Phase phase_{};
    slate_host_pid control_pid_{};
    slate_host_pid in_pid_{};
    slate_host_pid out_pid_{};
    uint32_t link_{};
    uint32_t epoch_{};
    uint32_t packet_identity_{};
    uint32_t tag_{};
    uint32_t attached_us_{};
    uint32_t state_us_{};
    uint32_t command_us_{};
    uint32_t nak_us_{};
    uint32_t last_lba_{};
    uint32_t enumeration_us_{};
    uint32_t operation_lba_{};
    uint32_t operation_us_{};
    uint32_t request_identity_{};
    uint32_t elapsed_us_{};
    uint32_t endpoint_seen_{};
    SectorRequest request_{};
    SectorStatus result_{};
    uint16_t vendor_{};
    uint16_t product_{};
    uint16_t length_{};
    uint16_t data_length_{};
    uint16_t offset_{};
    uint16_t data_actual_{};
    uint8_t control_packet_{};
    uint8_t blocks_{};
    uint8_t configuration_{};
    uint8_t interface_{};
    uint8_t bulk_in_{};
    uint8_t bulk_out_{};
    uint8_t in_packet_{};
    uint8_t out_packet_{};
    uint8_t bulk_clear_{};
    uint8_t descriptor_interfaces_{};
    uint8_t descriptor_endpoints_{};
    uint8_t descriptor_expected_{};
    bool attached_{};
    bool retired_{};
    bool configured_{};
    bool enumerated_{};
    bool recovery_used_{};
    bool pending_{};
    bool nacked_{};
    bool read_retried_{};
    bool read_operation_{};
    bool csw_retried_{};
    bool saw_interface_{};
    bool selecting_{};
    uint8_t setup_[setup_bytes]{};
    uint8_t wrapper_[cbw_bytes]{};
    uint8_t packet_[SLATE_HOST_PACKET_BYTES]{};
    uint8_t workspace_[msc_sector_bytes]{};
    const uint8_t* write_bytes_{};
    uint8_t* read_bytes_{};

    bool new_epoch(uint32_t now_us);
    void change_link(slate_host_port port, uint32_t now_us);
    void start_reset(uint32_t now_us);
    void fail(SectorStatus reason, uint32_t now_us);
    SectorStatus submit(Work work, uint32_t epoch, uint32_t lba, const uint8_t* bytes,
                        uint32_t now_us, SectorRequest& request, uint16_t blocks, uint8_t* destination);
    void finish_operation(SectorStatus result, uint32_t now_us);
    void begin(Work work, uint32_t now_us);
    void begin_control(uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint16_t length);
    void begin_bulk(uint8_t opcode, uint8_t cdb_length, uint16_t length);
    void service_transfer(uint32_t now_us);
    void finish_packet(uint16_t actual, uint16_t requested, uint32_t now_us);
    void packet_stalled(uint32_t now_us);
    void control_done(uint32_t now_us);
    void descriptor_step(uint32_t now_us);
    void bulk_done(uint32_t now_us);
    void sense_done(uint32_t now_us);
};
}
#endif
