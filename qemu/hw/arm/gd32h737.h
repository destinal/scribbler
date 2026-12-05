/*
 * GigaDevice GD32H737 (Cortex-M7, 600 MHz), as far as Creality's Klipper firmware for the K3's
 * mainboard uses it.  What it shares with the smaller chips - SysTick and the cycle counter,
 * the ports, the USART that carries Klipper, the boot loader on the serial line - is in
 * gd32f303.c; a chip of this family is made by gd32_init(..., GD32_H737, ...).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_ARM_GD32H737_H
#define HW_ARM_GD32H737_H

#include "gd32f303.h"

#define GD32H737_HZ         600000000
#define GD32H737_NIRQ       64      /* the firmware's vector table has 57; the chip has more */
#define GD32H737_USART2_IRQ 39
#define GD32H737_USART0_IRQ 37      /* the Creator 5's line to the printer (s->h7_creator5) */

/* a converter's input as the board is asked for it (GD32State.adc_read): 32 * converter + input */
#define GD32H737_ADC(unit, input)   ((unit) * 32 + (input))

/* the chip's memory and what only this family has, into s->mem; before the processor is made */
void gd32h737_map(GD32State *s, Object *owner, const char *name);
/* its interrupt lines; after the processor is made */
void gd32h737_connect(GD32State *s);
void gd32h737_reset(GD32State *s);
/*
 * The Creator 5's chip is held in reset or runs its ROM loader (gd32h737.c "the ROM loader"):
 * the firmware has not the serial line; a byte from the printer for the loader (true: taken)
 */
bool gd32h737_rom_open(GD32State *s);
bool gd32h737_rom_byte(GD32State *s, uint8_t b);
/* the reset line is held low by the printer's board; the ROM loader runs */
bool gd32h737_held(GD32State *s);
bool gd32h737_in_rom(GD32State *s);
/* the next reset finds BOOT0 high, whatever the board drives (a hand at the pin: chip-ctl "boot"); false: no lines here */
bool gd32h737_boot0_once(GD32State *s);

#endif
