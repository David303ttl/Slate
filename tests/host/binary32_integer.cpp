/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "binary32_integer.h"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <initializer_list>

template<uint32_t divisor>
void constant_division() {
    const auto check = [](uint64_t numerator) {
        const auto actual = slate::divide_u64_constant<divisor>(numerator);
        assert(actual.whole == numerator / divisor && actual.remainder == numerator % divisor);
    };
    for (uint32_t quotient : {0u, 1u, 2u, UINT32_MAX / 2, UINT32_MAX - 1, UINT32_MAX})
        for (uint32_t remainder : {0u, 1u, divisor / 2, divisor - 1})
            check(static_cast<uint64_t>(quotient) * divisor + remainder);
    uint32_t random = 0x573c0a19u;
    for (uint32_t i = 0; i < 400000; ++i) {
        random = random * 1664525u + 1013904223u;
        const uint32_t quotient = random;
        random = random * 1664525u + 1013904223u;
        check(static_cast<uint64_t>(quotient) * divisor + random % divisor);
    }
}

template<uint32_t divisor>
void wide_unsigned_division() {
    const auto check = [](uint64_t numerator) {
        const auto expected = numerator / divisor;
        const auto remainder = numerator % divisor;
        const auto fixed = slate::divide_u64_constant<divisor, uint64_t>(numerator);
        const auto variable = slate::divide_u64_by_u32(numerator, divisor);
        assert(fixed.whole == expected && fixed.remainder == remainder);
        assert(variable.whole == expected && variable.remainder == remainder);
    };
    for (const uint64_t numerator : {UINT64_C(0), uint64_t{divisor - 1}, uint64_t{divisor}, uint64_t{UINT32_MAX},
                                     uint64_t{UINT32_MAX} + 1, UINT64_MAX - divisor, UINT64_MAX - 1, UINT64_MAX})
        check(numerator);
    uint64_t number = UINT64_C(0xe346c1c880095ff9);
    for (uint32_t index = 0; index < 10000; ++index) {
        number = number * UINT64_C(6364136223846793005) + 1;
        check(number);
    }
}

SLATE_TEST(constant_and_wide_division) {
    constant_division<2>();
    constant_division<3>();
    constant_division<3997>();
    constant_division<168000000>();
    constant_division<0x7fffffff>();
    wide_unsigned_division<2>();
    wide_unsigned_division<3>();
    wide_unsigned_division<52500000>();
    wide_unsigned_division<0x7fffffff>();
}

SLATE_TEST(binary32_products_ceil_and_round) {
    uint32_t random = 0x573c0a19u;
    for (uint32_t i = 0; i < 200000; ++i) {
        random = random * 1664525u + 1013904223u;
        const float a = static_cast<float>(random) / 0x1p32f;
        const float b = static_cast<float>((random >> 9) + 1);
        assert(slate::ceil_binary32_product(a, b) == static_cast<uint32_t>(std::ceil(static_cast<double>(a) * b)));
        for (const int32_t offset : {-5, 0, 5}) for (const float sign : {-1.f, 1.f})
            assert(slate::round_binary32_product(a * sign, 90, offset) ==
                static_cast<float>(std::round(static_cast<double>(a) * sign * 90 + offset)));
    }
    for (const float a : {0.f, std::numeric_limits<float>::denorm_min(), 1.f,
            std::nextafter(1.f, 0.f), std::nextafter(1.f, 2.f), std::numeric_limits<float>::max()})
        for (const float b : {0.f, std::numeric_limits<float>::denorm_min(), 10.f, 1e9f})
            assert(slate::ceil_binary32_product(a, b) == static_cast<uint32_t>(
                std::fmin(static_cast<double>(UINT32_MAX), std::ceil(static_cast<double>(a) * b))));
}

SLATE_TEST(decimal_rounding_at_midpoints) {
    for (const float scale : {1.f, 10.f, 100.f, 1000.f, 1000000.f})
        for (int32_t i = -100; i <= 100; ++i) {
            const float midpoint = (static_cast<float>(i) + .5f) / scale;
            for (const float value : {std::nextafter(midpoint, -INFINITY), midpoint,
                    std::nextafter(midpoint, INFINITY)})
                assert(slate::round_binary32_decimal(value, scale) ==
                    static_cast<float>(std::round(static_cast<double>(value) * scale) / scale));
        }
}

SLATE_TEST(grid_midpoints_and_extremes) {
    const float minimum_grid_step = std::numeric_limits<float>::min() * 0x1p24f;
    for (const float step : {minimum_grid_step,
            std::nextafter(minimum_grid_step, INFINITY), 2 * minimum_grid_step, .01f, 1.f})
        for (const float minimum : {0.f, -step * 4, step * 4})
            for (const uint32_t index : {0u, 1u, 7u, 65534u, 8388606u, 8388607u}) {
                const float midpoint_index = static_cast<float>(index) + .5f;
                const double exact = static_cast<double>(midpoint_index) * step + minimum;
                const float midpoint = static_cast<float>(exact);
                for (const float value : {std::nextafter(midpoint, -INFINITY), midpoint,
                        std::nextafter(midpoint, INFINITY)})
                    assert(slate::at_or_above_binary32_grid(value, midpoint_index, step, minimum) ==
                        (static_cast<double>(value) >= exact));
            }
    for (const float step : {minimum_grid_step,
            std::nextafter(minimum_grid_step, INFINITY), .01f, 1.f})
        for (const uint32_t index : {8388606u, 8388607u}) {
            const float midpoint_index = static_cast<float>(index) + .5f;
            const float minimum = -static_cast<float>(index) * step;
            const double exact = static_cast<double>(midpoint_index) * step + minimum;
            const float midpoint = static_cast<float>(exact);
            for (const float value : {std::nextafter(midpoint, -INFINITY), midpoint,
                    std::nextafter(midpoint, INFINITY)})
                assert(slate::at_or_above_binary32_grid(value, midpoint_index, step, minimum) ==
                    (static_cast<double>(value) >= exact));
        }
    for (const float minimum : {0.f, -8388608.f})
        for (const uint32_t index : {8388606u, 8388607u}) {
            const float midpoint_index = static_cast<float>(index) + .5f;
            const double exact = static_cast<double>(midpoint_index) + minimum;
            const float midpoint = static_cast<float>(exact);
            for (const float value : {std::nextafter(midpoint, -INFINITY), midpoint,
                    std::nextafter(midpoint, INFINITY)})
                assert(slate::at_or_above_binary32_grid(value, midpoint_index, 1.f, minimum) ==
                    (static_cast<double>(value) >= exact));
        }

    const float minimum_subnormal = std::numeric_limits<float>::denorm_min();
    const float minimum_normal_low_bit = std::nextafter(
        std::numeric_limits<float>::min(), INFINITY);
    const float minimum_half_index = 0.5f;
    const float minimum_half_product = 0x1p-103f;
    assert(!slate::at_or_above_binary32_grid(minimum_half_product, minimum_half_index,
        minimum_grid_step, minimum_subnormal));
    assert(!slate::at_or_above_binary32_grid(minimum_half_product, minimum_half_index,
        minimum_grid_step, minimum_normal_low_bit));

    const float maximum_half_index = 8388607.5f;
    const float cancellation_step = 0x1p-102f;
    const float cancellation_minimum = -8388607.f * cancellation_step;
    assert(!slate::at_or_above_binary32_grid(std::nextafter(minimum_half_product, 0.f),
        maximum_half_index, cancellation_step, cancellation_minimum));
    assert(slate::at_or_above_binary32_grid(minimum_half_product, maximum_half_index,
        cancellation_step, cancellation_minimum));
    assert(slate::at_or_above_binary32_grid(std::nextafter(minimum_half_product, INFINITY),
        maximum_half_index, cancellation_step, cancellation_minimum));
    assert(!slate::at_or_above_binary32_grid(5.f, .5f, 6.f, 3.f));
    assert(slate::at_or_above_binary32_grid(6.f, .5f, 6.f, 3.f));
    assert(slate::at_or_above_binary32_grid(7.f, .5f, 6.f, 3.f));
    assert(!slate::at_or_above_binary32_grid(std::numeric_limits<float>::max(),
        maximum_half_index, std::numeric_limits<float>::max(),
        -std::numeric_limits<float>::max()));
    assert(!slate::at_or_above_binary32_grid(0.f, .5f, minimum_subnormal, 0.f));
    assert(slate::at_or_above_binary32_grid(0.f, .5f, minimum_subnormal,
        -minimum_subnormal));
}

SLATE_TEST(random_grid_comparisons) {
    uint32_t random = 0x6d2b79f5u;
    for (uint32_t i = 0; i < 50000; ++i) {
        random = random * 1664525u + 1013904223u;
        const float index = static_cast<float>(random & 0x007fffffu) + .5f;
        random = random * 1664525u + 1013904223u;
        const uint32_t step_bits = (25u + random % 230u) << 23 | (random & 0x007fffffu);
        float step;
        std::memcpy(&step, &step_bits, sizeof(step));
        random = random * 1664525u + 1013904223u;
        uint32_t minimum_bits = random;
        if ((minimum_bits & 0x7f800000u) == 0x7f800000u) minimum_bits -= 0x00800000u;
        float minimum;
        std::memcpy(&minimum, &minimum_bits, sizeof(minimum));
        random = random * 1664525u + 1013904223u;
        uint32_t value_bits = random;
        if ((value_bits & 0x7f800000u) == 0x7f800000u) value_bits -= 0x00800000u;
        float value;
        std::memcpy(&value, &value_bits, sizeof(value));
        const double exact = static_cast<double>(minimum) +
            static_cast<double>(index) * static_cast<double>(step);
        assert(slate::at_or_above_binary32_grid(value, index, step, minimum) ==
            (static_cast<double>(value) >= exact));
    }
}

SLATE_TEST(grid_cancellation_across_exponents) {
    uint32_t random = 0x573c0a19u;
    const float minimum_half_index = 0.5f;
    const float maximum_half_index = 8388607.5f;
    for (uint32_t exponent = 25; exponent <= 254; ++exponent) {
        random = random * 1664525u + 1013904223u;
        const uint32_t step_bits = exponent << 23 | (random & 0x007fffffu);
        float step;
        std::memcpy(&step, &step_bits, sizeof(step));
        const float indices[] = {minimum_half_index, maximum_half_index};
        for (const float index : indices) {
            const double product = static_cast<double>(index) * step;
            if (product > std::numeric_limits<float>::max()) continue;
            const float center = static_cast<float>(-product);
            for (const float minimum : {std::nextafter(center, -INFINITY), center,
                    std::nextafter(center, INFINITY)}) {
                if (!std::isfinite(minimum)) continue;
                const double exact = static_cast<double>(minimum) + product;
                const float rounded = static_cast<float>(exact);
                if (!std::isfinite(rounded)) continue;
                for (const float value : {std::nextafter(rounded, -INFINITY), rounded,
                        std::nextafter(rounded, INFINITY)}) {
                    if (!std::isfinite(value)) continue;
                    assert(slate::at_or_above_binary32_grid(value, index, step, minimum) ==
                        (static_cast<double>(value) >= exact));
                }
            }
        }
    }
}
