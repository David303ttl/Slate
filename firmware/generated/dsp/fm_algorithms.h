/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from definitions/dsp/fm_algorithms.json. Do not edit. */
#ifndef SLATE_GENERATED_FM_ALGORITHMS_H
#define SLATE_GENERATED_FM_ALGORITHMS_H
#include <cstdint>
#include "parameters.h"
namespace slate {
constexpr uint8_t fm_operator_count = 4;
constexpr uint8_t fm_algorithm_count = 34;
/* Distinct routes used by the catalog; each has one depth parameter. */
constexpr uint8_t fm_route_count = 12;
/* Most routes any one algorithm uses. */
constexpr uint8_t fm_algorithm_route_capacity = 6;
constexpr uint8_t fm_algorithm_title_characters = 11;
constexpr uint8_t fm_algorithm_map_rows = 3;
constexpr uint8_t fm_algorithm_map_columns = 20;
/* Bit d of destinations[m] routes operator m into operator d in the same sample (d > m);
 * bit d of delayed[m] routes the mean of m's two previous drives into d (d < m).
 * group_last[m] is the last operator of m's stepped (cyclic) group, or m for block rendering.
 * routes[0, route_count) index fm_route_fields in table order. */
struct FmAlgorithm {
    uint8_t destinations[fm_operator_count];
    uint8_t delayed[fm_operator_count];
    uint8_t group_last[fm_operator_count];
    uint8_t route_count;
    uint8_t routes[fm_algorithm_route_capacity];
    char title[fm_algorithm_title_characters + 1];
    char map[fm_algorithm_map_rows][fm_algorithm_map_columns + 1];
};
/* Route depth parameter by zero-based source and destination: engine-local value index and global ID. */
struct FmRouteField {
    uint8_t source;
    uint8_t destination;
    uint16_t value;
    uint16_t parameter;
};
inline constexpr FmRouteField fm_route_fields[fm_route_count] = {
    {0, 1, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_1_2, SLATE_PARAMETER_ENGINE_FM_ROUTE_1_2},
    {0, 2, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_1_3, SLATE_PARAMETER_ENGINE_FM_ROUTE_1_3},
    {0, 3, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_1_4, SLATE_PARAMETER_ENGINE_FM_ROUTE_1_4},
    {1, 2, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_2_3, SLATE_PARAMETER_ENGINE_FM_ROUTE_2_3},
    {1, 3, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_2_4, SLATE_PARAMETER_ENGINE_FM_ROUTE_2_4},
    {2, 3, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_3_4, SLATE_PARAMETER_ENGINE_FM_ROUTE_3_4},
    {1, 0, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_2_1, SLATE_PARAMETER_ENGINE_FM_ROUTE_2_1},
    {2, 0, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_3_1, SLATE_PARAMETER_ENGINE_FM_ROUTE_3_1},
    {2, 1, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_3_2, SLATE_PARAMETER_ENGINE_FM_ROUTE_3_2},
    {3, 0, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_4_1, SLATE_PARAMETER_ENGINE_FM_ROUTE_4_1},
    {3, 1, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_4_2, SLATE_PARAMETER_ENGINE_FM_ROUTE_4_2},
    {3, 2, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ROUTE_4_3, SLATE_PARAMETER_ENGINE_FM_ROUTE_4_3}
};
inline constexpr const FmRouteField* fm_route_field(uint16_t parameter) {
    switch (parameter) {
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_1_2: return &fm_route_fields[0];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_1_3: return &fm_route_fields[1];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_1_4: return &fm_route_fields[2];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_2_3: return &fm_route_fields[3];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_2_4: return &fm_route_fields[4];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_3_4: return &fm_route_fields[5];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_2_1: return &fm_route_fields[6];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_3_1: return &fm_route_fields[7];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_3_2: return &fm_route_fields[8];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_4_1: return &fm_route_fields[9];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_4_2: return &fm_route_fields[10];
    case SLATE_PARAMETER_ENGINE_FM_ROUTE_4_3: return &fm_route_fields[11];
    default: return nullptr;
    }
}
inline constexpr FmAlgorithm fm_algorithms[fm_algorithm_count] = {
    {{0, 0, 0, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 0, {0},
     "ADDITIVE", {"                    ", "1    2    3    4    ", "                    "}}, /* A01 additive */
    {{2, 0, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 2, {0, 5},
     "PAIRS", {"                    ", "1--->2    3--->4    ", "                    "}}, /* A02 pairs */
    {{2, 4, 0, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 2, {0, 3},
     "TRIO+1", {"                    ", "1--->2--->3    4    ", "                    "}}, /* A03 trio_plus_one */
    {{14, 0, 0, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 3, {0, 1, 2},
     "FAN OUT", {"     +-->2          ", "1----+-->3          ", "     +-->4          "}}, /* A04 fan_out */
    {{12, 12, 0, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 4, {1, 2, 3, 4},
     "2X2", {"1---+--->3          ", "    |               ", "2---+--->4          "}}, /* A05 two_by_two */
    {{2, 4, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 3, {0, 3, 5},
     "SERIAL", {"                    ", "1--->2--->3--->4    ", "                    "}}, /* A06 serial */
    {{2, 8, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 3, {0, 4, 5},
     "BRANCH MRG", {"1--->2---+          ", "         +-->4      ", "3--------+          "}}, /* A07 branch_merge */
    {{2, 12, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 4, {0, 3, 4, 5},
     "2ND FORK", {"     +--------+     ", "1--->2--->3---+-->4 ", "                    "}}, /* A08 second_fork */
    {{4, 4, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 3, {1, 3, 5},
     "DUAL INJ", {"1---+               ", "    +-->3--->4      ", "2---+               "}}, /* A09 dual_inject */
    {{4, 8, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 3, {1, 4, 5},
     "INJ MERGE", {"1--->3---+          ", "         +-->4      ", "2--------+          "}}, /* A10 inject_merge */
    {{4, 12, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 4, {1, 3, 4, 5},
     "INJ FORK", {"1------->3--->4     ", "         ^    ^     ", "2--------+----+     "}}, /* A11 inject_fork */
    {{8, 4, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 3, {2, 3, 5},
     "SIDE MERGE", {"1------------+      ", "             +-->4  ", "2--->3-------+      "}}, /* A12 side_merge */
    {{8, 8, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 3, {2, 4, 5},
     "TRIPLE MRG", {"1---+               ", "2---+--->4          ", "3---+               "}}, /* A13 triple_merge */
    {{8, 12, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 4, {2, 3, 4, 5},
     "MRG BYPASS", {"1--------+          ", "2--->3---+-->4      ", "+--------+          "}}, /* A14 merge_bypass */
    {{6, 4, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 4, {0, 1, 3, 5},
     "SHORTCUT", {"1--->2---+          ", "|        +-->3--->4 ", "+--------+          "}}, /* A15 shortcut */
    {{6, 8, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 4, {0, 1, 4, 5},
     "DIAMOND", {"    +-->2---+       ", "1---+       +-->4   ", "    +-->3---+       "}}, /* A16 diamond */
    {{6, 12, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 5, {0, 1, 3, 4, 5},
     "HYB DIAMOND", {"     +-->2------+   ", "1----+   +->3---+>4 ", "     +------^       "}}, /* A17 hybrid_diamond */
    {{10, 4, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 4, {0, 2, 3, 5},
     "ROOT BYPASS", {"+--------------v    ", "1--->2--->3--->4    ", "                    "}}, /* A18 root_bypass */
    {{10, 8, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 4, {0, 2, 4, 5},
     "ROOT MERGE", {"1--->2---+          ", "+--------+-->4      ", "  3------+          "}}, /* A19 root_merge */
    {{10, 12, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 5, {0, 2, 3, 4, 5},
     "MULTI BYPAS", {"1--->2--->3---+     ", "+----+--------+-->4 ", "                    "}}, /* A20 multi_bypass */
    {{12, 4, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 4, {1, 2, 3, 5},
     "CROSS CASC", {"+----------+        ", "1---+-->3--+-->4    ", "2---+               "}}, /* A21 cross_cascade */
    {{12, 8, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 4, {1, 2, 4, 5},
     "CROSS MERGE", {"+---------+         ", "1---->3---+-->4     ", "2---------+         "}}, /* A22 cross_merge */
    {{12, 12, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 5, {1, 2, 3, 4, 5},
     "DUAL CROSS", {"1---+-->3-----+     ", "    |         v     ", "2---+-------->4     "}}, /* A23 dual_cross */
    {{14, 4, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 5, {0, 1, 2, 3, 5},
     "WIDE CASC", {"+-----------+       ", "1--->2-+->3-+-->4   ", "+------+            "}}, /* A24 wide_cascade */
    {{14, 8, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 5, {0, 1, 2, 4, 5},
     "WIDE MERGE", {"1---+-->2---+       ", "|   +-->3---+-->4   ", "+-----------+       "}}, /* A25 wide_merge */
    {{14, 12, 8, 0}, {0, 0, 0, 0}, {0, 1, 2, 3}, 6, {0, 1, 2, 3, 4, 5},
     "FULL MATRIX", {"+----+------+       ", "1--->2-+->3-+-->4   ", "+------+            "}}, /* A26 full_matrix */
    {{2, 4, 8, 0}, {0, 0, 2, 0}, {0, 2, 2, 3}, 4, {0, 3, 5, 8},
     "MUTUAL 2-3", {"                    ", "1--->2--->3--->4    ", "     ^====*         "}}, /* A27 mutual */
    {{2, 4, 8, 0}, {0, 0, 0, 2}, {0, 3, 3, 3}, 4, {0, 3, 5, 10},
     "INNER LOOP", {"                    ", "1--->2--->3--->4    ", "     ^=========*    "}}, /* A28 inner_loop */
    {{2, 4, 8, 0}, {0, 0, 0, 1}, {3, 3, 3, 3}, 4, {0, 3, 5, 9},
     "FULL LOOP", {"                    ", "1--->2--->3--->4    ", "^==============*    "}}, /* A29 full_loop */
    {{2, 0, 8, 0}, {0, 1, 0, 4}, {1, 1, 3, 3}, 4, {0, 5, 6, 11},
     "DUAL MUTUAL", {"                    ", "1--->2    3--->4    ", "^====*    ^====*    "}}, /* A30 dual_mutual */
    {{2, 4, 8, 0}, {0, 1, 0, 4}, {1, 1, 3, 3}, 5, {0, 3, 5, 6, 11},
     "CASCADE", {"                    ", "1--->2--->3--->4    ", "^====*    ^====*    "}}, /* A31 cascade */
    {{2, 12, 8, 0}, {0, 1, 0, 0}, {1, 1, 2, 3}, 5, {0, 3, 4, 5, 6},
     "LOOP FORK", {"     +---------v    ", "1--->2--->3--->4    ", "^====*              "}}, /* A32 loop_fork */
    {{6, 4, 8, 0}, {0, 0, 0, 4}, {0, 1, 3, 3}, 5, {0, 1, 3, 5, 11},
     "LOOP MERGE", {"+---------v         ", "1--->2--->3--->4    ", "          ^====*    "}}, /* A33 loop_merge */
    {{10, 12, 8, 0}, {0, 0, 1, 0}, {2, 2, 2, 3}, 6, {0, 2, 3, 4, 5, 7},
     "TRIO DRIVE", {"+----+---------v    ", "1--->2--->3--->4    ", "^=========*         "}}, /* A34 trio_drive */
};
}
#endif
