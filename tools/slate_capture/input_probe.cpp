/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "capture.h"

#include <cstdlib>

// Exits with success when the Slate input delivers audio within the time given in milliseconds.
int main(int argc, char** argv) {
    using namespace slate_capture;
    using Clock = std::chrono::steady_clock;
    if (argc != 2)
        return EXIT_FAILURE;
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::strtoul(argv[1], nullptr, 10));
    Capture capture;
    capture.start();
    while (capture.status() != Status::connected) {
        if (Clock::now() >= deadline)
            return EXIT_FAILURE;
        capture.request(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(statePollMs));
    }
    return EXIT_SUCCESS;
}
