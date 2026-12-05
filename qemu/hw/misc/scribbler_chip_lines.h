/*
 * Lines from a printer's board to one of its controller chips that are not a serial line: the
 * chip's reset and its boot pin.  The board's emulator and the chip's are two programs; they
 * share a small file (cpu_clock_share_file()), named after the chips' world file: "world.lines"
 * in the folder both run in.  Each word is read and written atomically.  All zero is a board
 * that drives neither line: the reset released, the boot pin low.
 *
 * The FlashForge Creator 5: the X2600's PB17 is the mainboard chip's reset (NRST, active low),
 * PB18 its BOOT0 (x2600.c writes, gd32h737.c reads).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_MISC_SCRIBBLER_CHIP_LINES_H
#define HW_MISC_SCRIBBLER_CHIP_LINES_H

#define CHIP_LINES_FILE "world.lines"

typedef struct ChipLines {
    uint32_t boot0;                 /* the boot pin's level */
    uint32_t nrst_low;              /* the reset line is held low */
    uint32_t pulses;                /* how often it has gone low: a pulse shorter than the chip's look is not missed */
} ChipLines;

#endif
