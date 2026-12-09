/*
 * ST STM32F401 and STM32F446 (Cortex-M4F), as far as Klipper's STM32F4 builds use them
 * (stm32f4.c says what is modelled).  What they share with the GD32 chips - SysTick and the
 * cycle counter Klipper keeps time with, the ports (the F0/E230 register layout is the F4's),
 * USART1, EXTI - is gd32f303.c's; a chip of this family is made by stm32f4_chip() and then
 * gd32_init(..., GD32_STM32F4, ...).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_ARM_STM32F4_H
#define HW_ARM_STM32F4_H

#include "gd32f303.h"

enum { STM32F4_F401 = 401, STM32F4_F446 = 446 };

#define STM32F4_USART1_IRQ  37
#define STM32F4_APP_DEFAULT 0x08008000      /* behind a 32 KiB boot loader: Klipper's usual STM32F4 builds */

/*
 * Before gd32_init(), in place of gd32_whole(): an F401 (xC: 256 KiB of flash, 64 KiB of RAM)
 * or an F446 (xE: 512 KiB, 128 KiB), the crystal on its board (Hz; 0: none fitted), its 96-bit
 * number.  The family given to gd32_init() is GD32_STM32F4.
 */
void stm32f4_chip(GD32State *s, int variant, uint32_t crystal_hz, const uint8_t uid[12]);
/* ... and its USB port (OTG_FS on PA11/PA12) with the cable `usb` (usb_chip_link.h): Klipper's line on a USB build (the Octopus's); before gd32_init() */
void stm32f4_usb(GD32State *s, Chardev *usb);
/* the chip's memory and peripherals, into s->mem; before the processor is made (gd32_init()) */
void stm32f4_map(GD32State *s, Object *owner, const char *name);
/* its interrupt lines and the debug unit's ID; after the processor is made */
void stm32f4_connect(GD32State *s, Object *owner, const char *name, DeviceState *armv7m);
void stm32f4_reset(GD32State *s);
/*
 * The program is at APP (a .bin) in the flash, behind a boot loader that is not run here: the
 * processor starts as that loader starts the program (its vector table at APP).  A .hex file
 * says where it goes itself.  The address the program starts from.
 */
uint32_t stm32f4_load(GD32State *s, const char *file, uint32_t app);
uint32_t stm32f4_cpu_hz(GD32State *s);

#endif
