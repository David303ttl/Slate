/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TRANSPORT_TEST_SUPPORT_H
#define SLATE_TRANSPORT_TEST_SUPPORT_H
#include "shared_transport.h"

// A stopped transport at tick zero: loop 1 for every condition.
inline const slate::SharedTransport& idle_transport() {
    static const slate::SharedTransport transport = [] {
        slate::SharedTransport initialized{};
        initialized.initialize();
        return initialized;
    }();
    return transport;
}
#endif
