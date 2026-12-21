/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BOOT_IMAGE_ADMISSION_H
#define SLATE_BOOT_IMAGE_ADMISSION_H
#include "sha256.h"
#include "image_reasons.h"
#include "application_format.h"
#include "byte_reader.h"
namespace slate {
using ImageReader = ByteReader;
// Reader offsets are relative to the generated allocation; never image-selected addresses.
struct ImageTransfer { uint32_t stack; uint32_t reset; };
struct ImageAdmission { ImageReason reason; ImageTransfer transfer; };
enum class ImageCommit { present, erased };
constexpr uint32_t image_read_chunk_bytes = sha256_block_bytes;
struct ImageWorkspace {
 uint8_t manifest[SLATE_APPLICATION_MANIFEST_SIZE_BYTES];
 uint8_t chunk[image_read_chunk_bytes];
 Sha256 hash;
};
// On success chunk starts with the calculated digest. A nonzero exact length bounds file admission.
ImageAdmission admit_image(const ImageReader& reader, ImageWorkspace& workspace,
                           ImageCommit commit = ImageCommit::present, uint32_t exact_bytes = 0);
}
#endif
