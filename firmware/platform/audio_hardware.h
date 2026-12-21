/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_AUDIO_HARDWARE_H
#define SLATE_PLATFORM_AUDIO_HARDWARE_H
#include "audio_output.h"
#include "board_pins.h"
#include "registers.h"
#include "gpio.h"
#include "register_wait.h"
#include "cycle_spacing.h"
#include "nvic.h"

#define SLATE_AUDIO_SPI_CLOCK_ENABLE (UINT32_C(1) << UINT32_C(12))
#define SLATE_AUDIO_SPI_STATUS_OFFSET UINT32_C(0x08)
#define SLATE_AUDIO_SPI_DATA_OFFSET UINT32_C(0x0C)
#define SLATE_AUDIO_SPI_TX_EMPTY (UINT32_C(1) << UINT32_C(1))
#define SLATE_AUDIO_SPI_BUSY (UINT32_C(1) << UINT32_C(7))
#define SLATE_AUDIO_SPI_ERROR_MASK UINT32_C(0x170)
#define SLATE_AUDIO_SPI_COMPLETE_MASK (SLATE_AUDIO_SPI_BUSY | SLATE_AUDIO_SPI_ERROR_MASK | SLATE_AUDIO_SPI_TX_EMPTY)
#define SLATE_AUDIO_SPI_COMPLETE_STATUS SLATE_AUDIO_SPI_TX_EMPTY
/* RM0090: one-line transmit, 16-bit, software NSS, master, /8, mode 0. */
#define SLATE_AUDIO_SPI_CONTROL UINT32_C(0xCB54)
#define SLATE_AUDIO_STARTUP_POLL_LIMIT UINT32_C(1024)
/* DS21897A p6, 2.7..5.5 V, -40..125 C: tLD=100 ns,
 * tLS/tIDLE=40 ns, tCHS/tCSH=15 ns. NOP counts round up at 168 MHz. */
#define SLATE_AUDIO_LDAC_PULSE_CYCLES UINT32_C(17)
#define SLATE_AUDIO_LDAC_SETUP_CYCLES UINT32_C(7)
#define SLATE_AUDIO_CS_HOLD_CYCLES UINT32_C(3)
#define SLATE_AUDIO_CS_MASK ((UINT32_C(1) << SLATE_AUDIO_RIGHT_CS_PIN) | (UINT32_C(1) << SLATE_AUDIO_LEFT_CS_PIN))
#define SLATE_AUDIO_GPIO_OUTPUT_MODE UINT32_C(1)

static inline void slate_audio_hw_release_devices(void) {
    slate_gpio_write_mask(SLATE_AUDIO_GPIO_PORT, SLATE_AUDIO_CS_MASK, SLATE_AUDIO_CS_MASK);
}

static inline void slate_audio_hw_configure(void) {
    slate_gpio_enable_ports(SLATE_AUDIO_GPIO_CLOCKS);
    slate_audio_hw_release_devices();
    slate_gpio_write_port(SLATE_AUDIO_LDAC_GPIO_PORT, SLATE_AUDIO_LDAC_PIN, 1);
    slate_gpio_configure(SLATE_AUDIO_GPIO_PORT, SLATE_AUDIO_RIGHT_CS_PIN, SLATE_AUDIO_GPIO_OUTPUT_MODE, SLATE_GPIO_FAST_SPEED, SLATE_AUDIO_SPI_ALTERNATE);
    slate_gpio_configure(SLATE_AUDIO_GPIO_PORT, SLATE_AUDIO_LEFT_CS_PIN, SLATE_AUDIO_GPIO_OUTPUT_MODE, SLATE_GPIO_FAST_SPEED, SLATE_AUDIO_SPI_ALTERNATE);
    slate_gpio_configure(SLATE_AUDIO_LDAC_GPIO_PORT, SLATE_AUDIO_LDAC_PIN, SLATE_AUDIO_GPIO_OUTPUT_MODE, SLATE_GPIO_FAST_SPEED, SLATE_AUDIO_SPI_ALTERNATE);
    slate_gpio_configure(SLATE_AUDIO_GPIO_PORT, SLATE_AUDIO_SCK_PIN, SLATE_GPIO_ALTERNATE_MODE, SLATE_GPIO_FAST_SPEED, SLATE_AUDIO_SPI_ALTERNATE);
    slate_gpio_configure(SLATE_AUDIO_GPIO_PORT, SLATE_AUDIO_MOSI_PIN, SLATE_GPIO_ALTERNATE_MODE, SLATE_GPIO_FAST_SPEED, SLATE_AUDIO_SPI_ALTERNATE);
    SLATE_REGISTER(SLATE_RCC_APB2_ENABLE) |= SLATE_AUDIO_SPI_CLOCK_ENABLE;
    SLATE_REGISTER(SLATE_RCC_APB2_RESET) |= SLATE_AUDIO_SPI_CLOCK_ENABLE;
    SLATE_REGISTER(SLATE_RCC_APB2_RESET) &= ~SLATE_AUDIO_SPI_CLOCK_ENABLE;
    SLATE_REGISTER(SLATE_SPI1_BASE) = SLATE_AUDIO_SPI_CONTROL;
}

static inline int slate_audio_hw_wait_for_transfer(void) {
    return slate_register_wait(SLATE_SPI1_BASE + SLATE_AUDIO_SPI_STATUS_OFFSET,
        SLATE_AUDIO_SPI_COMPLETE_MASK, SLATE_AUDIO_SPI_COMPLETE_STATUS,
        SLATE_AUDIO_STARTUP_POLL_LIMIT);
}

/* The caller completes the transfer and releases both chip selects first. */
static inline void slate_audio_hw_latch_frame(void) {
    SLATE_PLATFORM_SPACING_CYCLES(SLATE_AUDIO_LDAC_SETUP_CYCLES);
    slate_gpio_write_port(SLATE_AUDIO_LDAC_GPIO_PORT, SLATE_AUDIO_LDAC_PIN, 0);
    SLATE_PLATFORM_SPACING_CYCLES(SLATE_AUDIO_LDAC_PULSE_CYCLES);
    slate_gpio_write_port(SLATE_AUDIO_LDAC_GPIO_PORT, SLATE_AUDIO_LDAC_PIN, 1);
}

static inline void slate_audio_hw_transmit(uint16_t word, uint32_t phase) {
    const uint32_t pin = (phase & 1) == 0 ? SLATE_AUDIO_RIGHT_CS_PIN : SLATE_AUDIO_LEFT_CS_PIN;
    SLATE_PLATFORM_SPACING_CYCLES(SLATE_AUDIO_LDAC_SETUP_CYCLES);
    slate_gpio_write_port(SLATE_AUDIO_GPIO_PORT, pin, 0);
    SLATE_PLATFORM_SPACING_CYCLES(SLATE_AUDIO_LDAC_SETUP_CYCLES);
    SLATE_REGISTER(SLATE_SPI1_BASE + SLATE_AUDIO_SPI_DATA_OFFSET) = word;
}

/* Output transport: TIM8 runs the phase schedule. Its update and compare DMA requests
 * (DMA2 channel 7: stream 1 UP, 2 CH1, 3 CH2, 4 CH3, 7 CH4) write the next phase period,
 * the chip selects, the LDAC pulse and the SPI word. */
#define SLATE_AUDIO_DMA_BASE SLATE_DMA2_BASE
#define SLATE_AUDIO_DMA_CLOCK_ENABLE (UINT32_C(1) << UINT32_C(22))
#define SLATE_AUDIO_TIMER_BASE SLATE_TIM8_BASE
#define SLATE_AUDIO_TIMER_CLOCK_ENABLE (UINT32_C(1) << UINT32_C(1))
#define SLATE_AUDIO_TIMER_CR1 UINT32_C(0x00)
#define SLATE_AUDIO_TIMER_DIER UINT32_C(0x0C)
#define SLATE_AUDIO_TIMER_SR UINT32_C(0x10)
#define SLATE_AUDIO_TIMER_CNT UINT32_C(0x24)
#define SLATE_AUDIO_TIMER_PSC UINT32_C(0x28)
#define SLATE_AUDIO_TIMER_ARR UINT32_C(0x2C)
#define SLATE_AUDIO_TIMER_CCR1 UINT32_C(0x34)
#define SLATE_AUDIO_TIMER_ENABLE UINT32_C(1)
#define SLATE_AUDIO_TIMER_DMA_REQUESTS UINT32_C(0x1F00)
#define SLATE_AUDIO_DMA_LOW_STATUS UINT32_C(0x00)
#define SLATE_AUDIO_DMA_LOW_CLEAR UINT32_C(0x08)
#define SLATE_AUDIO_DMA_HIGH_CLEAR UINT32_C(0x0C)
#define SLATE_AUDIO_DMA_STREAM_OFFSET UINT32_C(0x10)
#define SLATE_AUDIO_DMA_STREAM_STRIDE UINT32_C(0x18)
#define SLATE_AUDIO_DMA_CR UINT32_C(0x00)
#define SLATE_AUDIO_DMA_NDTR UINT32_C(0x04)
#define SLATE_AUDIO_DMA_PAR UINT32_C(0x08)
#define SLATE_AUDIO_DMA_M0AR UINT32_C(0x0C)
#define SLATE_AUDIO_DMA_M1AR UINT32_C(0x10)
#define SLATE_AUDIO_DMA_ENABLE UINT32_C(1)
#define SLATE_AUDIO_DMA_CURRENT_TARGET (UINT32_C(1) << UINT32_C(19))
#define SLATE_AUDIO_DMA_COMMON UINT32_C(0x0E030440)
#define SLATE_AUDIO_DMA_WORD32 UINT32_C(0x5000)
#define SLATE_AUDIO_DMA_WORD16 UINT32_C(0x2800)
#define SLATE_AUDIO_DMA_CIRCULAR UINT32_C(0x100)
#define SLATE_AUDIO_DMA_BLOCKS UINT32_C(0x40016)
#define SLATE_AUDIO_STREAM_PERIOD UINT32_C(1)
#define SLATE_AUDIO_STREAM_SELECT UINT32_C(2)
#define SLATE_AUDIO_STREAM_WORD UINT32_C(3)
#define SLATE_AUDIO_STREAM_LATCH_LOW UINT32_C(4)
#define SLATE_AUDIO_STREAM_LATCH_HIGH UINT32_C(7)
#define SLATE_AUDIO_IRQ UINT32_C(59)
#define SLATE_AUDIO_IRQ_URGENCY UINT32_C(0)
#define SLATE_AUDIO_WORD_FLAGS UINT32_C(0x0FC00000)
#define SLATE_AUDIO_WORD_COMPLETE (UINT32_C(1) << UINT32_C(27))
#define SLATE_AUDIO_WORD_ERRORS ((UINT32_C(1) << UINT32_C(25)) | (UINT32_C(1) << UINT32_C(24)))
/* Compare offsets within each phase in timer cycles: select the device, pulse LDAC in phase 0
 * (tLS, tLD), then load the word after tCSS. Requests are separated beyond DMA arbitration latency. */
#define SLATE_AUDIO_SELECT_OFFSET UINT32_C(8)
#define SLATE_AUDIO_LATCH_LOW_OFFSET UINT32_C(40)
#define SLATE_AUDIO_LATCH_HIGH_OFFSET UINT32_C(80)
#define SLATE_AUDIO_WORD_OFFSET UINT32_C(120)

static inline uint32_t slate_audio_hw_stream(uint32_t stream) {
    return SLATE_AUDIO_DMA_BASE + SLATE_AUDIO_DMA_STREAM_OFFSET + stream * SLATE_AUDIO_DMA_STREAM_STRIDE;
}

static inline void slate_audio_hw_stop_transport(void) {
    SLATE_REGISTER(SLATE_AUDIO_TIMER_BASE + SLATE_AUDIO_TIMER_CR1) = 0;
    SLATE_REGISTER(SLATE_AUDIO_TIMER_BASE + SLATE_AUDIO_TIMER_DIER) = 0;
    const uint32_t streams[] = {SLATE_AUDIO_STREAM_PERIOD, SLATE_AUDIO_STREAM_SELECT, SLATE_AUDIO_STREAM_WORD,
                                SLATE_AUDIO_STREAM_LATCH_LOW, SLATE_AUDIO_STREAM_LATCH_HIGH};
    for (uint32_t index = 0; index < sizeof(streams) / sizeof(streams[0]); ++index)
        SLATE_REGISTER(slate_audio_hw_stream(streams[index]) + SLATE_AUDIO_DMA_CR) = 0;
    slate_nvic_disable(SLATE_AUDIO_IRQ);
    slate_nvic_clear_pending(SLATE_AUDIO_IRQ);
    slate_audio_hw_release_devices();
    slate_gpio_write_port(SLATE_AUDIO_LDAC_GPIO_PORT, SLATE_AUDIO_LDAC_PIN, 1);
}

static inline void slate_audio_hw_fault_stop(void) {
    slate_audio_hw_stop_transport();
    SLATE_REGISTER(SLATE_SPI1_BASE) = 0;
}

static inline void slate_audio_hw_start_stream(uint32_t stream, uint32_t control, uint32_t peripheral,
                                               const void* first, const void* second, uint32_t count) {
    const uint32_t base = slate_audio_hw_stream(stream);
    SLATE_REGISTER(base + SLATE_AUDIO_DMA_CR) = 0;
    SLATE_REGISTER(base + SLATE_AUDIO_DMA_PAR) = peripheral;
    SLATE_REGISTER(base + SLATE_AUDIO_DMA_M0AR) = (uint32_t)(uintptr_t)first;
    SLATE_REGISTER(base + SLATE_AUDIO_DMA_M1AR) = (uint32_t)(uintptr_t)second;
    SLATE_REGISTER(base + SLATE_AUDIO_DMA_NDTR) = count;
    SLATE_REGISTER(base + SLATE_AUDIO_DMA_CR) = control;
    SLATE_REGISTER(base + SLATE_AUDIO_DMA_CR) = control | SLATE_AUDIO_DMA_ENABLE;
}

/* Starts phase 0 with two blocks queued. The four-entry tables must stay live while running. */
static inline void slate_audio_hw_start_transport(const uint32_t* periods, const uint32_t* selects,
                                                  const uint32_t* latch_low, const uint32_t* latch_high,
                                                  const uint16_t* first, const uint16_t* second) {
    SLATE_REGISTER(SLATE_RCC_AHB1_ENABLE) |= SLATE_AUDIO_DMA_CLOCK_ENABLE;
    SLATE_REGISTER(SLATE_RCC_APB2_ENABLE) |= SLATE_AUDIO_TIMER_CLOCK_ENABLE;
    SLATE_REGISTER(SLATE_AUDIO_DMA_BASE + SLATE_AUDIO_DMA_LOW_CLEAR) = UINT32_MAX;
    SLATE_REGISTER(SLATE_AUDIO_DMA_BASE + SLATE_AUDIO_DMA_HIGH_CLEAR) = UINT32_MAX;
    const uint32_t table = SLATE_AUDIO_DMA_COMMON | SLATE_AUDIO_DMA_WORD32 | SLATE_AUDIO_DMA_CIRCULAR;
    const uint32_t timer = SLATE_AUDIO_TIMER_BASE;
    slate_audio_hw_start_stream(SLATE_AUDIO_STREAM_PERIOD, table, timer + SLATE_AUDIO_TIMER_ARR,
                                periods, periods, SLATE_AUDIO_PHASES);
    slate_audio_hw_start_stream(SLATE_AUDIO_STREAM_SELECT, table,
                                SLATE_AUDIO_GPIO_PORT + SLATE_GPIO_SET_RESET_OFFSET, selects, selects,
                                SLATE_AUDIO_PHASES);
    slate_audio_hw_start_stream(SLATE_AUDIO_STREAM_LATCH_LOW, table,
                                SLATE_AUDIO_LDAC_GPIO_PORT + SLATE_GPIO_SET_RESET_OFFSET, latch_low, latch_low,
                                SLATE_AUDIO_PHASES);
    slate_audio_hw_start_stream(SLATE_AUDIO_STREAM_LATCH_HIGH, table,
                                SLATE_AUDIO_LDAC_GPIO_PORT + SLATE_GPIO_SET_RESET_OFFSET, latch_high, latch_high,
                                SLATE_AUDIO_PHASES);
    slate_audio_hw_start_stream(SLATE_AUDIO_STREAM_WORD,
                                SLATE_AUDIO_DMA_COMMON | SLATE_AUDIO_DMA_WORD16 | SLATE_AUDIO_DMA_BLOCKS,
                                SLATE_SPI1_BASE + SLATE_AUDIO_SPI_DATA_OFFSET, first, second, SLATE_AUDIO_BLOCK_WORDS);
    slate_nvic_set_priority(SLATE_AUDIO_IRQ, SLATE_AUDIO_IRQ_URGENCY);
    slate_nvic_clear_pending(SLATE_AUDIO_IRQ);
    slate_nvic_enable(SLATE_AUDIO_IRQ);
    SLATE_REGISTER(timer + SLATE_AUDIO_TIMER_CR1) = 0;
    SLATE_REGISTER(timer + SLATE_AUDIO_TIMER_PSC) = 0;
    SLATE_REGISTER(timer + SLATE_AUDIO_TIMER_ARR) = slate_audio_phase_cycles(0) - 1;
    const uint32_t offsets[] = {SLATE_AUDIO_SELECT_OFFSET, SLATE_AUDIO_WORD_OFFSET,
                                SLATE_AUDIO_LATCH_LOW_OFFSET, SLATE_AUDIO_LATCH_HIGH_OFFSET};
    for (uint32_t channel = 0; channel < sizeof(offsets) / sizeof(offsets[0]); ++channel)
        SLATE_REGISTER(timer + SLATE_AUDIO_TIMER_CCR1 + channel * sizeof(uint32_t)) = offsets[channel];
    SLATE_REGISTER(timer + SLATE_AUDIO_TIMER_CNT) = 0;
    SLATE_REGISTER(timer + SLATE_AUDIO_TIMER_SR) = 0;
    SLATE_REGISTER(timer + SLATE_AUDIO_TIMER_DIER) = SLATE_AUDIO_TIMER_DMA_REQUESTS;
    SLATE_REGISTER(timer + SLATE_AUDIO_TIMER_CR1) = SLATE_AUDIO_TIMER_ENABLE;
}

static inline uint32_t slate_audio_hw_take_word_flags(void) {
    const uint32_t flags = SLATE_REGISTER(SLATE_AUDIO_DMA_BASE + SLATE_AUDIO_DMA_LOW_STATUS) & SLATE_AUDIO_WORD_FLAGS;
    SLATE_REGISTER(SLATE_AUDIO_DMA_BASE + SLATE_AUDIO_DMA_LOW_CLEAR) = flags;
    return flags;
}

static inline uint32_t slate_audio_hw_idle_buffer(void) {
    return (SLATE_REGISTER(slate_audio_hw_stream(SLATE_AUDIO_STREAM_WORD) + SLATE_AUDIO_DMA_CR) &
            SLATE_AUDIO_DMA_CURRENT_TARGET) != 0 ? 0u : 1u;
}

static inline void slate_audio_hw_queue_block(uint32_t buffer, const uint16_t* words) {
    SLATE_REGISTER(slate_audio_hw_stream(SLATE_AUDIO_STREAM_WORD) +
                   (buffer == 0 ? SLATE_AUDIO_DMA_M0AR : SLATE_AUDIO_DMA_M1AR)) = (uint32_t)(uintptr_t)words;
}

static inline int slate_audio_hw_spi_error(void) {
    return (SLATE_REGISTER(SLATE_SPI1_BASE + SLATE_AUDIO_SPI_STATUS_OFFSET) & SLATE_AUDIO_SPI_ERROR_MASK) != 0;
}

#endif
