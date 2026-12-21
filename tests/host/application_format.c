/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_format.h"

_Static_assert(SLATE_APPLICATION_MANIFEST_OFFSET_BYTES == 512, "manifest offset");
_Static_assert(SLATE_APPLICATION_MANIFEST_SIZE_BYTES == 256, "manifest size");
_Static_assert(SLATE_APPLICATION_HEADER_SIZE_BYTES == 184, "manifest header size");
_Static_assert(SLATE_APPLICATION_MAGIC_FIELD_OFFSET_BYTES == 0, "magic field offset");
_Static_assert(SLATE_APPLICATION_SOURCE_IDENTITY_FIELD_OFFSET_BYTES == 88, "source identity offset");
_Static_assert(SLATE_APPLICATION_BUILD_IDENTITY_FIELD_OFFSET_BYTES == 120, "build identity offset");
_Static_assert(SLATE_APPLICATION_DIGEST_FIELD_OFFSET_BYTES == 152, "digest offset");
_Static_assert(SLATE_APPLICATION_DIGEST_OFFSET_BYTES == 664, "image digest offset");
_Static_assert(SLATE_APPLICATION_COMMIT_OFFSET_BYTES == 764, "commit offset");

int slate_application_format_c_probe(void) { return SLATE_APPLICATION_SCHEMA_VERSION == 1 ? 0 : 1; }
