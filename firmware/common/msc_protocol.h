/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MSC_PROTOCOL_H
#define SLATE_MSC_PROTOCOL_H
#include "byte_order.h"
namespace slate::msc {
namespace bot {
constexpr uint8_t msc = 8, transparent_scsi = 6, bulk_only = 0x50;
constexpr uint8_t get_max_lun = 0xFE, reset = 0xFF, interface_class_out = 0x21, interface_class_in = 0xA1;
constexpr uint8_t lun = 0, max_lun_bytes = 1, csw_bytes = 13;
constexpr uint32_t cbw_signature = 0x43425355, csw_signature = 0x53425355;
constexpr uint8_t tag_offset = 4, size_offset = 8, flags_offset = 12, lun_offset = 13;
constexpr uint8_t cdb_size_offset = 14, cdb_offset = 15;
constexpr uint8_t status_offset = 12, passed = 0, failed = 1;
}
namespace scsi {
constexpr uint8_t inquiry = 0x12, test_unit_ready = 0x00, request_sense = 0x03;
constexpr uint8_t read_capacity = 0x25, read = 0x28, write = 0x2a;
constexpr uint8_t short_cdb = 6, long_cdb = 10, inquiry_bytes = 36, sense_bytes = 18;
constexpr uint8_t sense_min_bytes = 8, capacity_bytes = 8, block_size_offset = 4;
constexpr uint8_t allocation_offset = 4, read_lba_offset = 2, read_blocks_offset = 8;
constexpr uint8_t direct_access = 0, inquiry_length_offset = 4, inquiry_length_header = 5;
constexpr uint8_t fixed_current = 0x70, descriptor_current = 0x72, sense_response_mask = 0x7F;
constexpr uint8_t sense_key_mask = 0x0F, fixed_key_offset = 2, fixed_asc_offset = 12;
constexpr uint8_t descriptor_key_offset = 1, descriptor_asc_offset = 2;
constexpr uint8_t sense_ascq_delta = 1, sense_additional_offset = 7, sense_header_bytes = 8;
constexpr uint8_t not_ready = 2, unit_attention = 6, data_protect = 7, aborted_command = 0x0B;
constexpr uint8_t logical_unit_not_ready = 4, becoming_ready = 1, medium_absent = 0x3A;
}
}
#endif
