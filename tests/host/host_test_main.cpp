/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
struct HostTest {
    const char* name;
    slate::test::HostTestFunction run;
};
std::vector<HostTest>& host_tests() {
    static std::vector<HostTest> tests;
    return tests;
}
slate::test::HostTestFunction& host_test_setup() {
    static slate::test::HostTestFunction setup = nullptr;
    return setup;
}
}  // namespace

bool slate::test::register_host_test(const char* name, HostTestFunction run) {
    for (const auto& test : host_tests()) SLATE_REQUIRE(std::strcmp(test.name, name) != 0);
    host_tests().push_back({name, run});
    return true;
}

bool slate::test::set_host_test_setup(HostTestFunction setup) {
    SLATE_REQUIRE(host_test_setup() == nullptr);
    host_test_setup() = setup;
    return true;
}

// Runs every registered test, or those whose names contain the optional argument; silent on success.
int main(int argc, char** argv) {
    const char* const filter = argc > 1 ? argv[1] : nullptr;
    unsigned run = 0;
    for (const auto& test : host_tests()) {
        if (filter != nullptr && std::strstr(test.name, filter) == nullptr) continue;
        if (host_test_setup() != nullptr) host_test_setup()();
        test.run();
        ++run;
    }
    if (run == 0) {
        std::fprintf(stderr, "no test matches '%s'\n", filter != nullptr ? filter : "");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
