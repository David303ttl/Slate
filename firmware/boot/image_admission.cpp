/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "image_admission.h"
#include "bytes_equal.h"
#include "byte_order.h"
#include "memory_layout.h"
namespace slate {
namespace {

constexpr uint32_t hex_bits = 4;
constexpr uint32_t decimal_digits = 10;
constexpr uint32_t hex_digits_per_byte = 2;
constexpr uint32_t reset_vector_offset = sizeof(uint32_t);
constexpr uint32_t vector_pair_bytes = reset_vector_offset + sizeof(uint32_t);
constexpr uint32_t thumb_instruction_bytes = 2;
constexpr uint32_t thumb_entry_bit = 1;
constexpr uint32_t identity_bytes = SLATE_APPLICATION_DIGEST_SIZE_BYTES;
constexpr uint32_t magic_bytes = sizeof(SLATE_APPLICATION_MAGIC)-1;
constexpr uint32_t reserved_end = SLATE_APPLICATION_COMMIT_OFFSET_BYTES-SLATE_APPLICATION_MANIFEST_OFFSET_BYTES;
constexpr uint32_t allocation_bytes = SLATE_LAYOUT_FLASH_APPLICATION_SIZE_BYTES;
struct HashExclusion { uint32_t offset; uint32_t size; };
constexpr HashExclusion image_hash_exclusions[] = {
 {SLATE_APPLICATION_DIGEST_OFFSET_BYTES,SLATE_APPLICATION_DIGEST_SIZE_BYTES},
 {SLATE_APPLICATION_COMMIT_OFFSET_BYTES,sizeof(uint32_t)},
};
static_assert(sha256_digest_bytes==SLATE_APPLICATION_DIGEST_SIZE_BYTES,"supported SHA-256 field");
static_assert(sizeof(SLATE_LAYOUT_TARGET)<=SLATE_APPLICATION_TARGET_SIZE_BYTES,"target field bounds");
static_assert(sizeof(SLATE_LAYOUT_IDENTITY_SHA256)==identity_bytes*hex_digits_per_byte+1,"layout digest encoding");
static_assert(SLATE_APPLICATION_DIGEST_OFFSET_BYTES+SLATE_APPLICATION_DIGEST_SIZE_BYTES<=SLATE_APPLICATION_COMMIT_OFFSET_BYTES,
              "ordered image hash exclusions");
bool identity(const uint8_t* bytes) {
 bool any_nonzero=false, any_nonerased=false;
 for(uint32_t i=0;i<identity_bytes;++i) { any_nonzero|=bytes[i]!=0; any_nonerased|=bytes[i]!=SLATE_APPLICATION_ERASED_BYTE; }
 return any_nonzero && any_nonerased;
}
uint8_t hex(char ch) { return static_cast<uint8_t>(ch<='9'?ch-'0':ch-'a'+static_cast<char>(decimal_digits)); }
bool stack_bank(uint32_t stack,uint32_t start,uint32_t end) { return stack>start && stack<=end; }
ImageAdmission reject(ImageReason reason) { return {reason,{0,0}}; }
struct ImageBounds { uint32_t size; uint32_t content; uint32_t executable; uint32_t executable_size; };
ImageReason validate_manifest(const uint8_t* m, ImageBounds& bounds, ImageCommit commit) {
 static_assert(SLATE_APPLICATION_ERASED_BYTE==UINT8_MAX,"erased Flash word");
 const uint32_t expected_commit=commit==ImageCommit::present?SLATE_APPLICATION_COMMIT_VALUE:UINT32_MAX;
 if(le32(m+reserved_end)!=expected_commit) return ImageReason::commit;
 if(!bytes_equal(m+SLATE_APPLICATION_MAGIC_FIELD_OFFSET_BYTES,reinterpret_cast<const uint8_t*>(SLATE_APPLICATION_MAGIC),magic_bytes) ||
    le32(m+SLATE_APPLICATION_SCHEMA_VERSION_FIELD_OFFSET_BYTES)!=SLATE_APPLICATION_SCHEMA_VERSION ||
    le32(m+SLATE_APPLICATION_MANIFEST_SIZE_BYTES_FIELD_OFFSET_BYTES)!=SLATE_APPLICATION_MANIFEST_SIZE_BYTES ||
    le32(m+SLATE_APPLICATION_BOOT_ABI_VERSION_FIELD_OFFSET_BYTES)!=SLATE_APPLICATION_BOOT_ABI_VERSION ||
    le32(m+SLATE_APPLICATION_LOAD_ADDRESS_FIELD_OFFSET_BYTES)!=SLATE_LAYOUT_FLASH_APPLICATION_START_ADDRESS) return ImageReason::format;
 const char* target=SLATE_LAYOUT_TARGET;
 for(uint32_t i=0;i<SLATE_APPLICATION_TARGET_SIZE_BYTES;++i) {
  const uint8_t expected=i<sizeof(SLATE_LAYOUT_TARGET)?static_cast<uint8_t>(target[i]):0;
  if(m[SLATE_APPLICATION_TARGET_FIELD_OFFSET_BYTES+i]!=expected) return ImageReason::target;
 }
 const char* layout=SLATE_LAYOUT_IDENTITY_SHA256;
 for(uint32_t i=0;i<identity_bytes;++i) {
  const uint32_t digit=i*hex_digits_per_byte;
  const uint8_t expected=static_cast<uint8_t>((hex(layout[digit])<<hex_bits)|hex(layout[digit+1]));
  if(m[SLATE_APPLICATION_LAYOUT_IDENTITY_FIELD_OFFSET_BYTES+i]!=expected) return ImageReason::layout;
 }
 if(!identity(m+SLATE_APPLICATION_SOURCE_IDENTITY_FIELD_OFFSET_BYTES) || !identity(m+SLATE_APPLICATION_BUILD_IDENTITY_FIELD_OFFSET_BYTES)) return ImageReason::identity;
 for(uint32_t i=SLATE_APPLICATION_HEADER_SIZE_BYTES;i<reserved_end;++i) if(m[i]!=SLATE_APPLICATION_ERASED_BYTE) return ImageReason::reserved;
 bounds.size=le32(m+SLATE_APPLICATION_IMAGE_SIZE_BYTES_FIELD_OFFSET_BYTES);
 bounds.content=le32(m+SLATE_APPLICATION_CONTENT_SIZE_BYTES_FIELD_OFFSET_BYTES);
 if(bounds.content<=SLATE_APPLICATION_EXECUTABLE_MIN_OFFSET_BYTES || bounds.content>allocation_bytes || bounds.size>allocation_bytes || bounds.size<bounds.content || bounds.size-bounds.content>=SLATE_APPLICATION_IMAGE_ALIGNMENT_BYTES || bounds.size%SLATE_APPLICATION_IMAGE_ALIGNMENT_BYTES!=0) return ImageReason::length;
 bounds.executable=le32(m+SLATE_APPLICATION_EXECUTABLE_OFFSET_BYTES_FIELD_OFFSET_BYTES);
 bounds.executable_size=le32(m+SLATE_APPLICATION_EXECUTABLE_SIZE_BYTES_FIELD_OFFSET_BYTES);
 if(bounds.executable<SLATE_APPLICATION_EXECUTABLE_MIN_OFFSET_BYTES || bounds.executable>bounds.content || bounds.executable_size<thumb_instruction_bytes || bounds.executable_size>bounds.content-bounds.executable) return ImageReason::executable;
 return ImageReason::valid;
}
ImageAdmission validate_vectors(const ImageReader& reader, ImageWorkspace& w, const ImageBounds& bounds) {
 if(!reader.read_at(allocation_bytes,0,w.chunk,vector_pair_bytes)) return reject(ImageReason::read_failure);
 const uint32_t stack=le32(w.chunk), reset=le32(w.chunk+reset_vector_offset);
 if(stack%SLATE_LAYOUT_STACK_ALIGNMENT_BYTES!=0 || !(stack_bank(stack,SLATE_LAYOUT_SRAM1_BASE_ADDRESS,SLATE_LAYOUT_SRAM1_END_ADDRESS_EXCLUSIVE) || stack_bank(stack,SLATE_LAYOUT_SRAM2_BASE_ADDRESS,SLATE_LAYOUT_RESET_REQUEST_START_ADDRESS) || stack_bank(stack,SLATE_LAYOUT_CCM_BASE_ADDRESS,SLATE_LAYOUT_CCM_END_ADDRESS_EXCLUSIVE))) return reject(ImageReason::stack);
 const uint32_t entry=reset&~thumb_entry_bit;
 const uint32_t exec_address=SLATE_LAYOUT_FLASH_APPLICATION_START_ADDRESS+bounds.executable;
 if((reset&thumb_entry_bit)==0 || entry<exec_address || entry-exec_address>bounds.executable_size-thumb_instruction_bytes) return reject(ImageReason::reset);
 return {ImageReason::valid,{stack,reset}};
}
void update_image_hash(Sha256& hash,const uint8_t* bytes,uint32_t offset,uint32_t count) {
 const uint32_t end=offset+count;
 uint32_t cursor=offset;
 for(const auto& exclusion:image_hash_exclusions) {
  if(cursor>=end) break;
  if(cursor<exclusion.offset) {
   const uint32_t span_end=end<exclusion.offset?end:exclusion.offset;
   sha256_update(hash,bytes+(cursor-offset),span_end-cursor);
   cursor=span_end;
  }
  const uint32_t exclusion_end=exclusion.offset+exclusion.size;
  if(cursor<exclusion_end && end>exclusion.offset) cursor=end<exclusion_end?end:exclusion_end;
 }
 if(cursor<end) sha256_update(hash,bytes+(cursor-offset),end-cursor);
}
ImageReason validate_contents(const ImageReader& reader, ImageWorkspace& w, const ImageBounds& bounds) {
 sha256_init(w.hash);
 for(uint32_t offset=0;offset<bounds.size;) {
  const uint32_t remaining=bounds.size-offset;
  const uint32_t count=remaining<image_read_chunk_bytes?remaining:image_read_chunk_bytes;
  if(!reader.read_at(allocation_bytes,offset,w.chunk,count)) return ImageReason::read_failure;
  const uint32_t padding_start=bounds.content>offset?bounds.content-offset:0;
  for(uint32_t i=padding_start;i<count;++i)
   if(w.chunk[i]!=SLATE_APPLICATION_ERASED_BYTE) return ImageReason::padding;
  update_image_hash(w.hash,w.chunk,offset,count);
  offset+=count;
 }
 sha256_finish(w.hash,w.chunk);
 if(!bytes_equal(w.chunk,w.manifest+SLATE_APPLICATION_DIGEST_FIELD_OFFSET_BYTES,sha256_digest_bytes)) return ImageReason::digest;
 return ImageReason::valid;
}
}
ImageAdmission admit_image(const ImageReader& reader, ImageWorkspace& w, ImageCommit commit, uint32_t exact_bytes) {
 if(!reader.read_at(allocation_bytes,SLATE_APPLICATION_MANIFEST_OFFSET_BYTES,w.manifest,sizeof(w.manifest))) return reject(ImageReason::read_failure);
 ImageBounds bounds{};
 const auto manifest=validate_manifest(w.manifest,bounds,commit);
 if(manifest!=ImageReason::valid) return reject(manifest);
 if(exact_bytes && bounds.size!=exact_bytes) return reject(ImageReason::length);
 const auto vectors=validate_vectors(reader,w,bounds);
 if(vectors.reason!=ImageReason::valid) return vectors;
 const auto contents=validate_contents(reader,w,bounds);
 return contents==ImageReason::valid ? vectors : reject(contents);
}
}
