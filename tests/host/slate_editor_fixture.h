/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TESTS_HOST_SLATE_EDITOR_FIXTURE_H
#define SLATE_TESTS_HOST_SLATE_EDITOR_FIXTURE_H

#include "catalog_model.h"
#include "editor_catalog.h"
#include "editor_catalog_embedded.h"
#include "host_test.h"

#include <array>
#include <cstring>
#include <string>


namespace slate_editor::fixture {

inline std::array<uint8_t, 32> catalog_sha256() {
    std::array<uint8_t, 32> digest{};
    std::memcpy(digest.data(), slate::editor_catalog::sha256, digest.size());
    return digest;
}

inline std::string catalog_json() {
    return {reinterpret_cast<const char*>(kEmbeddedEditorCatalogJson), kEmbeddedEditorCatalogJsonSize};
}

/* The embedded catalog, verified against its generated digest. */
inline CatalogModel catalog() {
    CatalogModel model;
    const auto digest = catalog_sha256();
    SLATE_REQUIRE(model.load_json(catalog_json(), &digest));
    return model;
}

/* One embedded catalog for every test of a program. */
inline const CatalogModel& shared_catalog() {
    static const CatalogModel model = catalog();
    return model;
}

} // namespace slate_editor::fixture
#endif
