/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "board_pins.h"
#include "audio_cadence.h"
#include "cycle_spacing.h"
#include "panel.h"
#include "gpio.h"
#include "panel_controls.h"

#define SLATE_PANEL_MINIMUM_PHASE_NANOSECONDS UINT32_C(500)
#define SLATE_PANEL_NANOSECONDS_PER_SECOND UINT64_C(1000000000)
#define SLATE_PANEL_MINIMUM_PHASE_CYCLES \
 (((uint64_t)SLATE_CORE_CLOCK_HZ * SLATE_PANEL_MINIMUM_PHASE_NANOSECONDS \
   + SLATE_PANEL_NANOSECONDS_PER_SECOND - UINT64_C(1)) \
  / SLATE_PANEL_NANOSECONDS_PER_SECOND)

void slate_platform_panel_init(void) {
 slate_gpio_enable_ports(SLATE_GPIOA_CLOCK_ENABLE);
 slate_gpio_write_port(SLATE_PANEL_GPIO_PORT,SLATE_PANEL_CLOCK_PIN,0);
 slate_gpio_write_port(SLATE_PANEL_GPIO_PORT,SLATE_PANEL_LOAD_PIN,1);
 slate_gpio_configure(SLATE_PANEL_GPIO_PORT,SLATE_PANEL_CLOCK_PIN,1,0,0);
 slate_gpio_configure(SLATE_PANEL_GPIO_PORT,SLATE_PANEL_LOAD_PIN,1,0,0);
 slate_gpio_configure(SLATE_PANEL_GPIO_PORT,SLATE_PANEL_DATA_PIN,0,0,0);
}
static uint32_t sample_bits(void) {
 slate_gpio_write_port(SLATE_PANEL_GPIO_PORT,SLATE_PANEL_LOAD_PIN,0);
 SLATE_PLATFORM_SPACING_CYCLES(SLATE_PANEL_MINIMUM_PHASE_CYCLES);
 slate_gpio_write_port(SLATE_PANEL_GPIO_PORT,SLATE_PANEL_LOAD_PIN,1);
 uint32_t bits=0;
 for(uint32_t bit=0;bit<SLATE_PANEL_SERIAL_BITS;++bit) {
  slate_gpio_write_port(SLATE_PANEL_GPIO_PORT,SLATE_PANEL_CLOCK_PIN,0);
  SLATE_PLATFORM_SPACING_CYCLES(SLATE_PANEL_MINIMUM_PHASE_CYCLES);
  const uint32_t high=(SLATE_REGISTER(SLATE_PANEL_GPIO_PORT+SLATE_GPIO_INPUT_OFFSET)>>SLATE_PANEL_DATA_PIN)&1;
  bits|=high<<bit;
  slate_gpio_write_port(SLATE_PANEL_GPIO_PORT,SLATE_PANEL_CLOCK_PIN,1);
  SLATE_PLATFORM_SPACING_CYCLES(SLATE_PANEL_MINIMUM_PHASE_CYCLES);
 }
 return bits;
}
int slate_platform_panel_sample(struct slate_panel_state* state) {
 if(state==0) return 0;
 const uint32_t bits=sample_bits();
 state->back=(uint8_t)(((bits>>SLATE_PANEL_BACK_BIT)&1)==0);
 state->push=(uint8_t)(((bits>>SLATE_PANEL_PUSH_BIT)&1)==0);
 /* Normalize R5 phase order so clockwise detents advance the selected item. */
 state->encoder=(uint8_t)(((bits>>SLATE_PANEL_ENCODER_B_BIT)&1)|(((bits>>SLATE_PANEL_ENCODER_A_BIT)&1)<<SLATE_ENCODER_SECOND_PHASE_SHIFT));
 return 1;
}
void slate_panel_decode_bits(uint32_t bits, struct slate_runtime_panel_sample* sample) {
 if(sample==0) return;
 const uint8_t low_bits[SLATE_PANEL_ENCODERS]={SLATE_PANEL_ENCODER_B_BIT,SLATE_PANEL_ENCODER2_LOW_BIT,SLATE_PANEL_ENCODER3_LOW_BIT,SLATE_PANEL_ENCODER4_LOW_BIT};
 const uint8_t high_bits[SLATE_PANEL_ENCODERS]={SLATE_PANEL_ENCODER_A_BIT,SLATE_PANEL_ENCODER2_HIGH_BIT,SLATE_PANEL_ENCODER3_HIGH_BIT,SLATE_PANEL_ENCODER4_HIGH_BIT};
 const uint8_t button_bits[SLATE_PANEL_BUTTONS]={SLATE_PANEL_SOUND_BIT,SLATE_PANEL_ENV_BIT,SLATE_PANEL_MOD_BIT,SLATE_PANEL_SEQ_BIT,SLATE_PANEL_PERF_BIT,SLATE_PANEL_TIMBRE_BIT,SLATE_PANEL_BACK_BIT,SLATE_PANEL_PUSH_BIT};
 sample->buttons=0;
 for(uint32_t encoder=0;encoder<SLATE_PANEL_ENCODERS;++encoder)
  sample->encoders[encoder]=(uint8_t)(((bits>>low_bits[encoder])&1)|(((bits>>high_bits[encoder])&1)<<SLATE_ENCODER_SECOND_PHASE_SHIFT));
 for(uint32_t button=0;button<SLATE_PANEL_BUTTONS;++button)
  if(((bits>>button_bits[button])&1)==0) sample->buttons|=(uint8_t)(UINT32_C(1)<<button);
}
int slate_platform_runtime_panel_sample(struct slate_runtime_panel_sample* sample) {
 if(sample==0) return 0;
 const uint32_t bits=sample_bits();
 slate_panel_decode_bits(bits,sample);
 return 1;
}
