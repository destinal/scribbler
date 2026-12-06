/*
 * Lines from a printer's board to its controller chips that are not a serial line: a chip's
 * reset and its boot pin, and the chips' switched supply.  The board's emulator and the chips'
 * are separate programs; they share a small file (cpu_clock_share_file()), named after the
 * chips' world file: "world.lines" in the folder all of them run in.  Each word is read and
 * written atomically.  All zero is a board that drives no line: the reset released, the boot
 * pin low, the supply on.
 *
 * The FlashForge Creator 5: the X2600's PB17 is the mainboard chip's reset (NRST, active low),
 * PB18 its BOOT0 (x2600.c writes, gd32h737.c reads).
 *
 * The Creality K1 family (X2000E): PB28 switches the supply of the three controller chips
 * (mainboard, nozzle, bed: supply_off), PA07 is the mainboard chip's NRST (nrst_low) - what
 * /usr/bin/mcu_reset.sh and the CFS-C firmware's check_fw.py pulse (x2000.c writes, gd32f303.c
 * reads for the chips whose emulators are told so: printer_boards.c supply-net, reset-line).
 * The board writes a level before it counts the change; a chip reads the count first.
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
    uint32_t supply_off;            /* the chips' switched supply is off */
    uint32_t supply_cycles;         /* how often it has gone off: likewise */
} ChipLines;

#endif
