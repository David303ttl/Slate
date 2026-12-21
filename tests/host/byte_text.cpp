/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "byte_order.h"
#include "decimal_text.h"
#include "elapsed_time.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {
SLATE_TEST(byte_order) {
    const uint8_t wire[] = {0x12, 0x34, 0x56, 0x78};
    assert(slate::le16(wire) == 0x3412u && slate::le32(wire) == 0x78563412u);
    assert(slate::be16(wire) == 0x1234u && slate::be32(wire) == 0x12345678u);
    assert(slate::load_le(wire, 3) == 0x563412u && slate::load_be(wire, 3) == 0x123456u);
    assert(slate::load_le(wire, 0) == 0 && slate::load_be(wire, 1) == 0x12u);

    uint8_t bytes[6] = {0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA};
    slate::store_le(bytes + 1, 3, 0xFF563412u);
    const uint8_t le3[] = {0xAA, 0x12, 0x34, 0x56, 0xAA, 0xAA};
    assert(std::memcmp(bytes, le3, sizeof(bytes)) == 0);
    slate::store_be(bytes + 1, 3, 0xFF123456u);
    assert(std::memcmp(bytes, le3, sizeof(bytes)) == 0);
    slate::store_le16(bytes, 0xBEEFu);
    assert(bytes[0] == 0xEF && bytes[1] == 0xBE && bytes[2] == 0x34);
    slate::store_le32(bytes, UINT32_MAX - 1u);
    assert(slate::le32(bytes) == UINT32_MAX - 1u && bytes[4] == 0xAA);
    slate::store_be32(bytes + 1, 0x01020304u);
    assert(bytes[1] == 0x01 && bytes[4] == 0x04 && slate::be32(bytes + 1) == 0x01020304u && bytes[5] == 0xAA);
}

SLATE_TEST(decimal_text) {
    char digits[] = "xxxxx";
    slate::write_decimal_digits(digits + 1, 3, 7);
    assert(std::strcmp(digits, "x007x") == 0);
    slate::write_decimal_digits(digits + 1, 3, 1234);
    assert(std::strcmp(digits, "x234x") == 0);

    char cells[] = "......";
    char* first = slate::write_decimal_before(cells + 6, 0);
    assert(first == cells + 5 && std::strcmp(cells, ".....0") == 0);
    first = slate::write_decimal_before(cells + 6, 4096, 4);
    assert(first == cells + 2 && std::strcmp(cells, "..4096") == 0);
    assert(slate::write_decimal_before(cells + 6, 12345, 4) == nullptr);
    assert(slate::write_decimal_before(cells + 6, 9, 0) == nullptr);

    uint32_t value = 99;
    const uint8_t text[] = {'0', '4', '2', '/'};
    assert(slate::read_decimal_digits(text, 3, value) && value == 42);
    assert(slate::read_decimal_digits(text, 0, value) && value == 0);
    assert(!slate::read_decimal_digits(text, 4, value));
}

SLATE_TEST(elapsed_time) {
    assert(!slate::elapsed(1000, 900, 101) && slate::elapsed(1001, 900, 101));
    assert(slate::elapsed(5, UINT32_MAX - 4, 10) && !slate::elapsed(4, UINT32_MAX - 4, 10));
    assert(slate::elapsed(7, 7, 0));
}
}
