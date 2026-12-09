/*
 * The flash controller (FMC) of a GD32F30x with up to 512 KiB of flash ("HD": one bank, pages of
 * 2 KiB), as its programs and its debug port use it.  Plain C, no emulator in it: gd32f303.c
 * has it for the chips, the stand-alone test of the debug port (../misc/scribbler_swd_test.c)
 * for a chip of its own.
 *
 * From GigaDevice's GD32F30x User Manual (Rev 3.0), chapter 2, and the GD32F303xB data sheet
 * (Rev 1.1), table 4-21:
 *   - registers at 0x4002 2000: WS 0x00, KEY0 0x04, OBKEY 0x08, STAT0 0x0c, CTL0 0x10, ADDR0
 *     0x14, OBSTAT 0x1c, WP 0x20, WSEN 0xfc, PID 0x100.  A second bank's registers (KEY1 0x44,
 *     STAT1 0x4c, CTL1 0x50, ADDR1 0x54) are for flash above 512 KiB, in pages of 4 KiB from
 *     0x0808 0000: chips with more than 512 KiB only (GD32F30x_XD, _CL).  Here there is none:
 *     CTL1 reads locked and takes nothing;
 *   - CTL0 is locked after a reset (LK, reads 0x80); 0x45670123 then 0xCDEF89AB to KEY0 open
 *     it, LK set by the program locks it again; "any wrong operations to the FMC_KEY0, set the
 *     LK bit to 1, and lock FMC_CTL0 register, and lead to a bus error" (2.3.3) - the bus error
 *     is the answer to the write here; whether the lock then holds until a reset the manual
 *     does not say, and here it does not: the right keys open it again;
 *   - page erase: PER, the page's address in ADDR0, START; BUSY while it runs, then ENDF, and
 *     START reads 0 again.  Mass erase: MER, START;
 *   - programming: PG, then a write of a word or a half word to the flash itself.  "If the
 *     address has not been erased, PGERR bit ... will be set when program the address except
 *     programming 0x0" (2.3.6); with WSEN.BPEN set the check is off and "the FMC can program
 *     each bit" (2.4.13): bits go from 1 to 0, never back;
 *   - times: a word 47.5 us typical (215 us at most), a page erase 45 ms (800 ms), a mass erase
 *     1 s (12 s).  The typical ones are taken; `prog_ns` set: a word takes that long and the
 *     erases their longest times, for trying a programming tool against a chip at the slow end
 *     of what the data sheet allows (or past it).
 *
 * Not from the manual (it says "check BUSY ... otherwise wait" and no more): what the chip does
 * with an erase command or a program write that comes while BUSY.  Here it is dropped and
 * counted (`while_busy`), so a programmer that does not wait shows.  Protected pages (WP), the
 * option bytes and their commands (OBER, OBPG) and the interrupts (ENDIE, ERRIE) are not
 * modelled; a write to the flash without PG, or while locked, sets WPERR and changes nothing
 * (as this model did before; the manual does not say).
 *
 * Time: every call says what time it is, in nanoseconds of the caller's own clock, and which
 * clock that is - the chip's program and the debug port's host (another emulator) each have
 * their own, and an operation's BUSY is measured on the clock of who started it.  A caller on
 * the other clock sees it busy until the starter's next call shows it over.  A clock that is
 * not `timed`: its operations are over at once (the chip's own programs, as before this file).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_ARM_GD32_FMC_H
#define HW_ARM_GD32_FMC_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define GD32_FMC_BUSY       (1u << 0)
#define GD32_FMC_PGERR      (1u << 2)
#define GD32_FMC_WPERR      (1u << 4)
#define GD32_FMC_ENDF       (1u << 5)
#define GD32_FMC_PG         (1u << 0)
#define GD32_FMC_PER        (1u << 1)
#define GD32_FMC_MER        (1u << 2)
#define GD32_FMC_START      (1u << 6)
#define GD32_FMC_LK         (1u << 7)
#define GD32_FMC_BPEN       (1u << 1)

#define GD32_FMC_PROG_NS    47500ll
#define GD32_FMC_ERASE_NS   45000000ll
#define GD32_FMC_MERASE_NS  1000000000ll
#define GD32_FMC_PROG_MAX_NS    215000ll
#define GD32_FMC_ERASE_MAX_NS   800000000ll
#define GD32_FMC_MERASE_MAX_NS  12000000000ll

typedef struct Gd32Fmc {
    uint8_t *flash;                 /* the chip's flash, from 0x0800 0000 */
    uint32_t size, page;
    void *opaque;
    void (*touched)(void *opaque, uint32_t at, uint32_t len);      /* these bytes of the flash changed */
    bool timed[2];                  /* per clock (0: the chip's program, 1: the debug port's host): operations take their time */
    int64_t prog_ns;                /* not 0: a word takes this long, the erases the data sheet's longest times */
    bool zero_ok;                   /* zeros may be programmed over anything (the GD32's rule; off: only over erased bytes) */

    bool locked;
    int key;
    uint32_t stat, ctl, addr, wsen;
    bool busy;                      /* an operation runs ... */
    int busy_clock;                 /* ... started on this clock ... */
    int64_t busy_until;             /* ... over at this time of it */
    unsigned while_busy;            /* commands and writes dropped because one was running */
    /* what a programmer did, for a report: words written, erases, the shortest time from one program write to the next */
    unsigned n_programs, n_erases;
    int64_t last_program, least_between;
} Gd32Fmc;

static inline void gd32_fmc_reset(Gd32Fmc *f)
{
    f->locked = true;
    f->key = 0;
    f->stat = f->ctl = f->addr = f->wsen = 0;
    f->busy = false;
}

static inline bool gd32_fmc_busy(Gd32Fmc *f, int clock, int64_t now)
{
    if (f->busy && clock == f->busy_clock && now >= f->busy_until) {
        f->busy = false;
        f->stat |= GD32_FMC_ENDF;
    }
    return f->busy;
}

static inline void gd32_fmc_begin(Gd32Fmc *f, int clock, int64_t now, int64_t ns)
{
    if (f->timed[clock]) {
        f->busy = true;
        f->busy_clock = clock;
        f->busy_until = now + ns;
    } else {
        f->stat |= GD32_FMC_ENDF;
    }
}

static inline uint32_t gd32_fmc_read(Gd32Fmc *f, unsigned reg, int clock, int64_t now)
{
    bool busy = gd32_fmc_busy(f, clock, now);

    switch (reg) {
    case 0x0c: return f->stat | (busy ? GD32_FMC_BUSY : 0);
    case 0x10: return f->ctl | (f->locked ? GD32_FMC_LK : 0) | (busy && (f->ctl & (GD32_FMC_PER | GD32_FMC_MER)) ? GD32_FMC_START : 0);
    case 0x14: return f->addr;
    case 0x50: return GD32_FMC_LK;              /* the second bank, which a chip of up to 512 KiB has not */
    case 0xfc: return f->wsen;
    }
    return 0;
}

/* false: a bus error (a wrong key) */
static inline bool gd32_fmc_write(Gd32Fmc *f, unsigned reg, uint32_t val, int clock, int64_t now)
{
    bool busy = gd32_fmc_busy(f, clock, now);

    switch (reg) {
    case 0x04:                                  /* two keys, one after the other, open it */
        if (val == 0x45670123 && f->key == 0) {
            f->key = 1;
        } else if (val == 0xcdef89ab && f->key == 1) {
            f->locked = false;
            f->key = 0;
        } else {
            f->locked = true;
            f->key = 0;
            return false;
        }
        break;
    case 0x0c:
        f->stat &= ~(val & (GD32_FMC_PGERR | GD32_FMC_WPERR | GD32_FMC_ENDF));
        break;
    case 0x10:
        if (f->locked) {
            break;
        }
        if (busy) {
            if (val & GD32_FMC_START) {
                f->while_busy++;
            }
            if (val & GD32_FMC_LK) {
                f->locked = true;
            }
            break;                              /* (the command bits stay the running operation's) */
        }
        f->ctl = val & 0x3f;
        if ((val & GD32_FMC_START) && (val & GD32_FMC_MER)) {
            memset(f->flash, 0xff, f->size);
            gd32_fmc_begin(f, clock, now, f->prog_ns ? GD32_FMC_MERASE_MAX_NS : GD32_FMC_MERASE_NS);
            if (f->touched) {
                f->touched(f->opaque, 0, f->size);
            }
        } else if ((val & GD32_FMC_START) && (val & GD32_FMC_PER)) {
            uint32_t at = (f->addr - 0x08000000u) & ~(f->page - 1);

            if (f->addr >= 0x08000000u && at < f->size) {
                memset(f->flash + at, 0xff, f->page);
                f->n_erases++;
                gd32_fmc_begin(f, clock, now, f->prog_ns ? GD32_FMC_ERASE_MAX_NS : GD32_FMC_ERASE_NS);
                if (f->touched) {
                    f->touched(f->opaque, at, f->page);
                }
            } else {
                f->stat |= GD32_FMC_WPERR;
            }
        }
        if (val & GD32_FMC_LK) {
            f->locked = true;
        }
        break;
    case 0x14:
        f->addr = val;
        break;
    case 0xfc:
        f->wsen = val & 3;
        break;
    }
    return true;
}

/* a write of `size` bytes to the flash itself, at `at` from its start */
static inline void gd32_fmc_program(Gd32Fmc *f, uint32_t at, uint32_t val, unsigned size, int clock, int64_t now)
{
    uint8_t *p = f->flash + at;
    unsigned i;

    if (f->timed[clock] && f->last_program && (!f->least_between || now - f->last_program < f->least_between)) {
        f->least_between = now - f->last_program;
    }
    f->last_program = f->timed[clock] ? now : 0;
    if (gd32_fmc_busy(f, clock, now)) {
        f->while_busy++;
        return;
    }
    if (f->locked || !(f->ctl & GD32_FMC_PG) || size < 2 || at + size > f->size) {
        f->stat |= GD32_FMC_WPERR;
        return;
    }
    if (f->wsen & GD32_FMC_BPEN) {
        for (i = 0; i < size; i++) {
            p[i] &= val >> (8 * i);             /* bit by bit: ones become zeros */
        }
    } else {
        for (i = 0; i < size && (val || !f->zero_ok); i++) {
            if (p[i] != 0xff) {
                f->stat |= GD32_FMC_PGERR;      /* not erased, and not zeros that are written: nothing is */
                return;
            }
        }
        for (i = 0; i < size; i++) {
            p[i] = val >> (8 * i);
        }
    }
    f->n_programs++;
    gd32_fmc_begin(f, clock, now, f->prog_ns ?: GD32_FMC_PROG_NS);
    if (f->touched) {
        f->touched(f->opaque, at, size);
    }
}

#endif
