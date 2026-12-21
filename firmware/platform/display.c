/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "board_pins.h"
#include "display_registers.h"
#include "timebase.h"
#include "display.h"
#include "display_geometry.h"
#include "gpio.h"
#define SLATE_DISPLAY_ROWS_PER_BANK UINT32_C(2)
#define SLATE_DISPLAY_DATA_MASK (SLATE_DISPLAY_NIBBLE_MASK << SLATE_DISPLAY_DATA_FIRST_PIN)
struct slate_display_transfer_state { uint32_t ready_us; uint8_t initialized; };
struct slate_display_transfer_state slate_display_transfer;
static int nibble(uint32_t bits) {
 slate_gpio_write_mask(SLATE_DISPLAY_GPIO_PORT,SLATE_DISPLAY_DATA_MASK,bits<<SLATE_DISPLAY_DATA_FIRST_PIN);
 slate_gpio_write_port(SLATE_DISPLAY_GPIO_PORT,SLATE_DISPLAY_ENABLE_PIN,1);
 if(!slate_platform_wait_us(SLATE_DISPLAY_STROBE_US)) return 0;
 slate_gpio_write_port(SLATE_DISPLAY_GPIO_PORT,SLATE_DISPLAY_ENABLE_PIN,0);
 return slate_platform_wait_us(SLATE_DISPLAY_STROBE_US);
}
static int send(uint32_t byte,uint32_t data) {
 slate_gpio_write_port(SLATE_DISPLAY_GPIO_PORT,SLATE_DISPLAY_RS_PIN,data);
 return nibble(byte>>SLATE_DISPLAY_DATA_PINS) && nibble(byte&SLATE_DISPLAY_NIBBLE_MASK) && slate_platform_wait_us(SLATE_DISPLAY_COMMAND_WAIT_US);
}
int slate_platform_display_init(void) {
 slate_display_transfer.initialized=0;
 slate_gpio_enable_ports(SLATE_GPIOA_CLOCK_ENABLE);
 for(uint32_t pin=SLATE_DISPLAY_RS_PIN;pin<SLATE_DISPLAY_DATA_FIRST_PIN+SLATE_DISPLAY_DATA_PINS;++pin) {
  slate_gpio_write_port(SLATE_DISPLAY_GPIO_PORT,pin,0);slate_gpio_configure(SLATE_DISPLAY_GPIO_PORT,pin,1,0,0);
 }
 if(!slate_platform_wait_us(SLATE_DISPLAY_POWER_WAIT_US)) return 0;
 if(!nibble(SLATE_DISPLAY_INIT_8BIT) || !slate_platform_wait_us(SLATE_DISPLAY_FIRST_WAIT_US)) return 0;
 if(!nibble(SLATE_DISPLAY_INIT_8BIT) || !slate_platform_wait_us(SLATE_DISPLAY_INIT_WAIT_US)) return 0;
 if(!nibble(SLATE_DISPLAY_INIT_8BIT) || !slate_platform_wait_us(SLATE_DISPLAY_INIT_WAIT_US)) return 0;
 if(!nibble(SLATE_DISPLAY_INIT_4BIT) || !slate_platform_wait_us(SLATE_DISPLAY_INIT_WAIT_US)) return 0;
 const int success=send(SLATE_DISPLAY_FUNCTION,0) && send(SLATE_DISPLAY_OFF,0) && send(SLATE_DISPLAY_CLEAR,0) && slate_platform_wait_us(SLATE_DISPLAY_CLEAR_WAIT_US) && send(SLATE_DISPLAY_ENTRY_INCREMENT,0) && send(SLATE_DISPLAY_ON,0);
 slate_display_transfer.initialized=(uint8_t)success;
 slate_display_transfer.ready_us=slate_platform_time_us();
 return success;
}
int slate_platform_display_byte(uint8_t byte,uint8_t data,uint32_t now_us) {
 if(!slate_display_transfer.initialized || data>1) return -1;
 if((int32_t)(now_us-slate_display_transfer.ready_us)<0) return 0;
 slate_gpio_write_port(SLATE_DISPLAY_GPIO_PORT,SLATE_DISPLAY_RS_PIN,data);
 if(!nibble(byte>>SLATE_DISPLAY_DATA_PINS) || !nibble(byte&SLATE_DISPLAY_NIBBLE_MASK)) {
  slate_display_transfer.initialized=0;
  return -1;
 }
 slate_display_transfer.ready_us=slate_platform_time_us()+SLATE_DISPLAY_COMMAND_WAIT_US;
 return 1;
}
static uint32_t row_address(uint32_t row) {
 return (row%SLATE_DISPLAY_ROWS_PER_BANK)*SLATE_DISPLAY_ROW_PAIR_OFFSET+(row/SLATE_DISPLAY_ROWS_PER_BANK)*SLATE_DISPLAY_COLUMNS;
}
int slate_platform_display_cursor(uint32_t position,uint32_t now_us) {
 if(position>=SLATE_DISPLAY_COLUMNS*SLATE_DISPLAY_ROWS) return -1;
 const uint32_t address=row_address(position/SLATE_DISPLAY_COLUMNS)+position%SLATE_DISPLAY_COLUMNS;
 return slate_platform_display_byte((uint8_t)(SLATE_DISPLAY_ADDRESS_COMMAND|address),0,now_us);
}
int slate_platform_display_glyph(uint32_t code,uint32_t now_us) {
 if(code>=SLATE_DISPLAY_GLYPH_COUNT) return -1;
 return slate_platform_display_byte((uint8_t)(SLATE_DISPLAY_CGRAM_COMMAND|(code*SLATE_DISPLAY_GLYPH_ROWS)),0,now_us);
}
int slate_platform_display_write(const char* cells,uint32_t count) {
 if(cells==0 || count!=SLATE_DISPLAY_COLUMNS*SLATE_DISPLAY_ROWS) return 0;
 for(uint32_t row=0;row<SLATE_DISPLAY_ROWS;++row) {
  const uint32_t address=row_address(row);
  if(!send(SLATE_DISPLAY_ADDRESS_COMMAND|address,0)) return 0;
  for(uint32_t col=0;col<SLATE_DISPLAY_COLUMNS;++col) if(!send((uint8_t)cells[row*SLATE_DISPLAY_COLUMNS+col],1)) return 0;
 }
 return 1;
}
