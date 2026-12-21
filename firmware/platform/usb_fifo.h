/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_USB_FIFO_H
#define SLATE_USB_FIFO_H
#include "usb_registers.h"
static inline void slate_usb_fifo_flush_tx(uint32_t endpoint) {
 SLATE_REGISTER(SLATE_USB_GRSTCTL) = SLATE_USB_TX_FLUSH | (endpoint << SLATE_USB_TX_FLUSH_NUMBER_SHIFT);
}
static inline void slate_usb_fifo_write(uint32_t fifo, const uint8_t* bytes, uint32_t count) {
 uint32_t offset = 0;
 for (; count - offset >= SLATE_USB_WORD_BYTES; offset += SLATE_USB_WORD_BYTES) {
  uint32_t value;
  __builtin_memcpy(&value, bytes + offset, sizeof(value));
  SLATE_REGISTER(fifo) = value;
 }
 if (offset < count) {
  uint32_t value = 0;
  for (uint32_t byte = 0; byte < SLATE_USB_WORD_BYTES && offset + byte < count; ++byte)
   value |= (uint32_t)bytes[offset + byte] << (byte * SLATE_USB_BITS_PER_BYTE);
  SLATE_REGISTER(fifo) = value;
 }
}
static inline void slate_usb_fifo_read_at(uint32_t fifo, uint8_t* bytes, uint32_t count) {
 uint32_t offset = 0;
 /* The target and host tools store the FIFO's low byte first. */
 for (; count - offset >= SLATE_USB_WORD_BYTES; offset += SLATE_USB_WORD_BYTES) {
  const uint32_t value = SLATE_REGISTER(fifo);
  __builtin_memcpy(bytes + offset, &value, sizeof(value));
 }
 if (offset == count) return;
 const uint32_t tail = SLATE_REGISTER(fifo);
 for (uint32_t byte = 0; offset + byte < count; ++byte)
  bytes[offset + byte] = (uint8_t)(tail >> (byte * SLATE_USB_BITS_PER_BYTE));
}
static inline void slate_usb_fifo_read(uint8_t* bytes, uint32_t count) {
 slate_usb_fifo_read_at(SLATE_USB_FIFO_BASE, bytes, count);
}
#endif
