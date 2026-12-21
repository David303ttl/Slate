/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from definitions/boot/maintenance.json. Do not edit. */
#ifndef SLATE_GENERATED_IMAGE_REASONS_H
#define SLATE_GENERATED_IMAGE_REASONS_H
#include <stdint.h>
namespace slate { enum class ImageReason : uint32_t { valid, read_failure, commit, format, target, layout, identity, reserved, length, executable, stack, reset, padding, digest }; }
#endif
