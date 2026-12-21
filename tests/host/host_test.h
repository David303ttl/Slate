/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_HOST_TEST_H
#define SLATE_HOST_TEST_H
#include <cstdio>
#include <cstdlib>

namespace slate::test {
using HostTestFunction = void (*)();
bool register_host_test(const char* name, HostTestFunction run);
// Sets the fixture reset that runs before every test of the program.
bool set_host_test_setup(HostTestFunction setup);
[[noreturn]] inline void fail_host_test(const char* condition, const char* file, int line) {
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, condition);
    std::abort();
}
}

// Fails the running test; unlike assert, it stays active in release builds.
#define SLATE_REQUIRE(condition) \
    ((condition) ? static_cast<void>(0) : ::slate::test::fail_host_test(#condition, __FILE__, __LINE__))

// Defines a test that host_test_main runs after the program's setup.
#define SLATE_TEST(name) \
    static void name(); \
    static const bool name##_registered = ::slate::test::register_host_test(#name, name); \
    static void name()

#endif
