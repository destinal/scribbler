/*
 * The debug port's pins on a GD32F303 and an STM32F103 (gd32f303.c), and on a GD32E230.
 *
 * F303 / F103: after a reset five pins belong to the debug port (SWJ-DP), not to the program:
 *   PA13 JTMS/SWDIO (the port's own pull-up), PA14 JTCK/SWCLK (pull-down), PA15 JTDI (pull-up),
 *   PB3 JTDO/TRACESWO (no pull), PB4 NJTRST (pull-up).
 * Whatever the port's registers (GPIOx_CTL, OCTL) say, the program does not drive them; what it
 * reads in ISTAT is the pin's level (the input stage samples the pin whatever has it), so a pin
 * nothing drives reads the debug port's pull.  The program hands them over by writing SWJ_CFG,
 * bits 26:24 of AFIO_PCF0 (AFIO + 0x04; the F103's AFIO_MAPR):
 *   000  full SWJ, JTAG-DP and SW-DP (the reset state): all five held
 *   001  full SWJ without NJTRST: PB4 free
 *   010  JTAG-DP off, SW-DP on: PA15, PB3, PB4 free
 *   100  JTAG-DP and SW-DP off: all five free; nothing answers on SWDIO/SWCLK
 *   other values: no effect (GigaDevice's library writes 1111 into bits 27:24 to leave it)
 * A pin given back is the GPIO's again, as its registers stand (after a reset: a floating input).
 * SWJ_CFG is write-only: it reads 0 here (the manuals: "undefined").  A later write of 000 - a
 * read-modify-write of PCF0 that keeps what it read - takes the pins back.  A reset of the chip
 * (not of the debug port) puts it back to 000.
 * Sources: GD32F30x User Manual Rev 3.0, 8.3.1, 8.4.3 (table 8-3), 8.5.10, 11.2.2; RM0008 Rev 21
 * (STM32F1), AFIO_MAPR and 31.4.3.  Not modelled: the trace pins (PB3 cannot be given back while
 * asynchronous trace runs; nothing here traces), JTAG itself.
 *
 * E230: only SWD, on PA13 (SWDIO) and PA14 (SWCLK), and no SWJ_CFG: the two pins come out of a
 * reset in their alternate function 0 (the debug port) with pulls - GPIOA_CTL 0x2800 0000,
 * GPIOA_PUD 0x2400 0000 - and the program takes them by setting another mode (GD32E23x User
 * Manual Rev 1.0, 6.3.1, 6.4.1, 6.4.4, 9.2.1).
 *
 * Pure C: the stand-alone test (gd32_swj_test.c) builds it without QEMU.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_ARM_GD32_SWJ_H
#define HW_ARM_GD32_SWJ_H

#include <stdint.h>
#include <stdbool.h>

#define GD32_SWJ_SHIFT      24
#define GD32_SWJ_BITS       (7u << GD32_SWJ_SHIFT)
#define GD32_SWJ_FULL       0u          /* the reset state */
#define GD32_SWJ_NO_NJTRST  1u
#define GD32_SWJ_SWD_ONLY   2u
#define GD32_SWJ_OFF        4u

#define GD32_E230_GPIOA_CTL 0x28000000u /* PA13, PA14: alternate function */
#define GD32_E230_GPIOA_PUD 0x24000000u /* PA13 pulled up, PA14 down */

/* the SWJ_CFG a chip has, kept in bits 26:24 of its PCF0 */
static inline unsigned gd32_swj_cfg(uint32_t pcf0)
{
    return pcf0 >> GD32_SWJ_SHIFT & 7;
}

/* PCF0 (kept as `pcf0`) written with `val`: what is kept */
static inline uint32_t gd32_pcf0_write(uint32_t pcf0, uint32_t val)
{
    unsigned cfg = gd32_swj_cfg(val);

    if (cfg != GD32_SWJ_FULL && cfg != GD32_SWJ_NO_NJTRST && cfg != GD32_SWJ_SWD_ONLY && cfg != GD32_SWJ_OFF) {
        cfg = gd32_swj_cfg(pcf0);               /* no effect */
    }
    return (val & ~GD32_SWJ_BITS) | cfg << GD32_SWJ_SHIFT;
}

/* ... and read: SWJ_CFG is write-only */
static inline uint32_t gd32_pcf0_read(uint32_t pcf0)
{
    return pcf0 & ~GD32_SWJ_BITS;
}

/* the pins of port `port` (0 = A) that the debug port holds with this SWJ_CFG */
static inline uint16_t gd32_swj_held(unsigned cfg, unsigned port)
{
    static const uint16_t a = 1u << 13 | 1u << 14 | 1u << 15, b = 1u << 3 | 1u << 4;

    switch (cfg) {
    case GD32_SWJ_FULL:      return port == 0 ? a : port == 1 ? b : 0;
    case GD32_SWJ_NO_NJTRST: return port == 0 ? a : port == 1 ? 1u << 3 : 0;
    case GD32_SWJ_SWD_ONLY:  return port == 0 ? 1u << 13 | 1u << 14 : 0;
    }
    return 0;
}

/* the debug port's own pulls on the pins it holds: *up, *down (JTDO, PB3, has none) */
static inline void gd32_swj_pulls(unsigned cfg, unsigned port, uint16_t *up, uint16_t *down)
{
    uint16_t held = gd32_swj_held(cfg, port);

    *up = held & (port == 0 ? 1u << 13 | 1u << 15 : port == 1 ? 1u << 4 : 0);
    *down = held & (port == 0 ? 1u << 14 : 0);
}

/* SWDIO and SWCLK reach the SW-DP */
static inline bool gd32_swj_sw_dp(unsigned cfg)
{
    return cfg != GD32_SWJ_OFF;
}

/* what the debug port uses the pin for, for a report */
static inline const char *gd32_swj_pin_role(unsigned port, unsigned n)
{
    if (port == 0) {
        return n == 13 ? "SWDIO" : n == 14 ? "SWCLK" : n == 15 ? "JTDI" : "";
    }
    return port == 1 && n == 3 ? "JTDO" : port == 1 && n == 4 ? "NJTRST" : "";
}

#endif
