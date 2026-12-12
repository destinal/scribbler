/*
 * GigaDevice GD32F303 (Cortex-M4, 120 MHz), as far as Creality's Klipper firmware for the
 * Ender-3 V3 KE mainboard uses it: clock and power control (every clock is ready at once),
 * GPIO ports, ADC0 (a conversion is done at once), USART1, the watchdog (never bites), and
 * the two counters the firmware keeps time with.
 *
 * Time: Klipper reads the debug unit's cycle counter (DWT CYCCNT) as its clock and uses
 * SysTick as a one-shot ("LOAD = n; VAL = 0; LOAD = 0").  Both are made here from one count of
 * CPU cycles, taken from the virtual clock, so they agree to the cycle; this replaces QEMU's
 * SysTick, which does not reload on the write to VAL before LOAD is cleared again.
 *
 * Register layouts: GigaDevice's GD32F30x firmware library, and Creality's Klipper source
 * (src/gd32).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include <glib/gstdio.h>
#include "qemu/main-loop.h"
#include "qemu/units.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qemu/error-report.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "system/address-spaces.h"
#include "exec/cputlb.h"
#include "exec/tb-flush.h"
#include "system/runstate.h"
#include "hw/core/cpu.h"
#include "system/cpu-timers.h"
#include "gd32f303.h"
#include "hw/intc/armv7m_nvic.h"
#include "gd32h737.h"
#include "n32g4xx.h"
#include "stm32f4.h"
#include "t113_rs485.h"
#include "target/arm/cpu.h"
#include "target/arm/internals.h"
#define CHIP_FLASH_FOPEN g_fopen    /* (file names as glib has them, on every system) */
#include "chip_loaders.c.inc"
#include "../misc/scribbler_chip_lines.h"
#include "../misc/scribbler_swd.h"
#include "qemu/thread.h"
#include "chip_fault.c.inc"
#include "gd32_swj.h"

#define FLASH_BASE      0x08000000
#define FLASH_SIZE      (512 * KiB)
#define GD32_APP_OFFSET 0x3000
#define LOADER_AREA_SUFFIX ".loader"     /* beside the chip's program file: its first 12 KiB, once written through the debug port */
#define SRAM_BASE       0x20000000
#define SRAM_SIZE       (64 * KiB)
#define PERIPH_BASE     0x40000000
#define PERIPH_SIZE     0x00030000

#define FWDGT           0x03000
#define USART1          0x04400
#define USART2          0x04800
#define PMU             0x07000
#define AFIO            0x10000
#define EXTI            0x10400
#define GPIOA           0x10800         /* a port every 0x400 */
#define ADC0            0x12400
#define RCU             0x21000
#define FMC             0x22000

#define USART1_IRQ      38

/* ---- time ---- */

uint64_t gd32_cycles(GD32State *s)
{
    if (s->whole) {
        /* the clock's speed is what the firmware has set (rcu_changed()): counted from when it last changed */
        return s->cyc_base + muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->cyc_t0, s->hz, NANOSECONDS_PER_SECOND);
    }
    return muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), s->hz, NANOSECONDS_PER_SECOND);
}

/* when the count of cycles reaches `cyc`, in the machine's time */
static int64_t cycles_at(GD32State *s, uint64_t cyc)
{
    if (s->whole) {
        return s->cyc_t0 + muldiv64_round_up(cyc > s->cyc_base ? cyc - s->cyc_base : 0, NANOSECONDS_PER_SECOND, s->hz);
    }
    return muldiv64_round_up(cyc, NANOSECONDS_PER_SECOND, s->hz);
}

/* for the board: when a count of gd32_cycles() is reached (a whole chip's clock changes speed: not the count over the speed) */
int64_t gd32_cycles_time(GD32State *s, uint64_t cyc)
{
    return cycles_at(s, cyc);
}

/*
 * Polled (st_skip, the E230): without its interrupt the count running out is only seen in
 * COUNTFLAG, so it is worked out when the firmware reads it (systick_catch_up()), not by a
 * timer - setting a timer takes the processor out of its run of instructions, many thousands
 * of times a second in the bed chip's waits of 1 and 2 us.
 */
static bool systick_polled(GD32State *s)
{
    return s->st_skip && !(s->st_ctrl & 2);
}

static void systick_arm(GD32State *s)
{
    if (s->st_armed && (s->st_ctrl & 1) && !systick_polled(s)) {
        timer_mod(s->st_timer, cycles_at(s, s->st_zero_at));
    } else {
        timer_del(s->st_timer);
    }
}

/* the count has run out (perhaps more than once) by now: COUNTFLAG, the interrupt, the reload */
static void systick_catch_up(GD32State *s)
{
    uint64_t now = gd32_cycles(s);

    while (s->st_armed && (s->st_ctrl & 1) && now >= s->st_zero_at) {
        s->st_ctrl |= 1 << 16;                  /* COUNTFLAG */
        if (s->st_ctrl & 2) {
            qemu_irq_pulse(s->st_irq);
        }
        if (s->st_load) {
            s->st_zero_at += s->st_load + 1;
        } else {
            s->st_armed = false;                /* a reload value of zero stops it */
        }
    }
}

static void systick_expired(void *opaque)
{
    GD32State *s = opaque;

    systick_catch_up(s);
    systick_arm(s);
}

static uint64_t systick_read(void *opaque, hwaddr addr, unsigned size)
{
    GD32State *s = opaque;
    uint64_t now, v;

    if (systick_polled(s)) {
        systick_catch_up(s);
    }
    switch (addr) {
    case 0x0:
        v = s->st_ctrl;
        s->st_ctrl &= ~(1 << 16);
        if (systick_polled(s) && !(v & (1 << 16)) && (v & 1) && s->st_armed) {
            /*
             * Polled, and not run out yet: a busy wait (the bed chip's 1 and 2 us between gauge
             * clock edges, many thousands a second).  The wait's instructions are counted as
             * run now (as many as there are before the next timer), and the loop reads
             * COUNTFLAG set next time round.
             */
            cpu_io_wait_ns(cycles_at(s, s->st_zero_at) - qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        }
        return v;
    case 0x4:
        return s->st_load;
    case 0x8:
        if (s->st_val_wait_ns) {
            /*
             * A whole chip that asks for it (a filament unit's): the count read in a loop is a
             * busy wait (RT-Thread's microsecond delays, the units' bit-banged buses) - each read
             * is taken as that many ns of the loop run now (never past the next timer), so a
             * wait costs a few reads instead of thousands.
             */
            cpu_io_wait_ns(s->st_val_wait_ns);
        }
        now = gd32_cycles(s);
        return s->st_armed && (s->st_ctrl & 1) && s->st_zero_at > now ? s->st_zero_at - now : 0;
    }
    return 0;
}

static void systick_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    GD32State *s = opaque;

    if (systick_polled(s)) {
        systick_catch_up(s);
    }
    switch (addr) {
    case 0x0:
        s->st_ctrl = (s->st_ctrl & (1 << 16)) | (val & 7);
        break;
    case 0x4:
        s->st_load = val & 0xffffff;
        return;                                 /* taken up at the next reload */
    case 0x8:                                   /* any write: count to zero, reload at the next cycle */
        s->st_ctrl &= ~(1 << 16);
        s->st_armed = s->st_load != 0;
        s->st_zero_at = gd32_cycles(s) + s->st_load + 1;
        break;
    }
    systick_arm(s);
}

static const MemoryRegionOps systick_ops = {
    .read = systick_read, .write = systick_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4, .valid.max_access_size = 4,
};

static uint64_t dwt_read(void *opaque, hwaddr addr, unsigned size)
{
    GD32State *s = opaque;

    switch (addr) {
    case 0x0: return s->dwt_ctrl | 0x40000000;  /* four comparators, a cycle counter */
    case 0x4: return (uint32_t)(gd32_cycles(s) + s->cyc_offset);
    }
    return 0;
}

static void dwt_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    GD32State *s = opaque;

    switch (addr) {
    case 0x0: s->dwt_ctrl = val & 1; break;     /* the counter runs whether enabled or not */
    case 0x4: s->cyc_offset = (int64_t)(uint32_t)val - (int64_t)gd32_cycles(s); break;
    }
}

static const MemoryRegionOps dwt_ops = {
    .read = dwt_read, .write = dwt_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4, .valid.max_access_size = 4,
};

/* ---- GPIO ---- */

/* what the chip itself puts on the pins of a port */
static void port_drive(GD32Port *p, uint16_t *drive, uint16_t *level)
{
    int n;

    *drive = *level = 0;
    for (n = 0; n < 16 && p->e230; n++) {
        bool high = p->octl >> n & 1;

        if (((p->mode >> (2 * n)) & 3) != 1 || ((p->omode >> n & 1) && high)) {
            continue;                           /* not an output, or open drain and released */
        }
        *drive |= 1 << n;
        *level |= high << n;
    }
    for (n = 0; n < 16 && !p->e230; n++) {
        unsigned m = (p->ctl >> (4 * n)) & 0xf;
        bool high = p->octl >> n & 1;

        if (!(m & 3) || (m & 8)) {
            continue;                           /* input, or handed to a peripheral */
        }
        if ((m & 4) && high) {
            continue;                           /* open drain, released */
        }
        *drive |= 1 << n;
        *level |= high << n;
    }
    /* (an F303's pins that its debug port still holds: what the port's registers say does not reach them; gd32_swj.h) */
    *drive &= ~p->swj_held;
    *level &= ~p->swj_held;
}

static uint16_t port_levels(GD32Port *p)
{
    uint16_t v = 0, pulled = 0, drive, level;
    int n;

    for (n = 0; n < 16; n++) {
        if (p->e230) {                          /* the chip's own pull: 1 up, 2 down */
            v |= (((p->pud >> (2 * n)) & 3) == 1) << n;
        } else if (((p->ctl >> (4 * n)) & 0xf) == 8) { /* input with the chip's own pull, up or down by OCTL */
            pulled |= 1 << n;
        }
    }
    v |= p->octl & pulled;
    v = (v & ~p->swj_held) | p->swj_up;             /* the debug port's own pulls on its pins, not the port's */
    v = (v & ~p->pulled) | (p->idle & p->pulled);   /* the board's resistor is the stronger one */
    v = (v & ~p->ext_drive) | (p->ext_level & p->ext_drive);
    port_drive(p, &drive, &level);
    return (v & ~drive) | level;
}

static void port_changed(GD32State *s, int n)
{
    GD32Port *p = &s->port[n];
    uint16_t drive, level, diff;
    int i;

    port_drive(p, &drive, &level);
    diff = (drive ^ p->out_drive) | ((level ^ p->out_level) & drive);
    p->out_drive = drive;
    p->out_level = level;
    for (i = 0; diff && s->pin_out; i++, diff >>= 1) {
        if (diff & 1) {
            s->pin_out(s->board, n * 16 + i, drive >> i & 1 ? level >> i & 1 : -1);
        }
    }
}

/*
 * ---- EXTI (F303): an interrupt from a pin's edge ----
 * Sixteen lines; line n is pin n of the port AFIO's EXTISS registers choose for it (four bits
 * a line, 0 = port A).  A rising edge sets the line's pending bit if its bit in RTEN is set, a
 * falling one if FTEN's; pending and enabled (INTEN) is an interrupt: one each for lines 0 to
 * 4 (6 to 10), one for 5 to 9 (23), one for 10 to 15 (40).  Pending is cleared by writing 1.
 * As Creality's firmware for the K3's tool head uses it [0x08007810, 0x08003ea0 there]: both
 * edges of PA15, the wire from the mainboard that says when to record the accelerometer.
 * The lines are looked at whenever a pin can have changed: the board drove one, or the chip's
 * port registers were written.
 */
#define EXTI_INTEN  (0x00 / 4)
#define EXTI_RTEN   (0x08 / 4)
#define EXTI_FTEN   (0x0c / 4)
#define EXTI_SWIEV  (0x10 / 4)
#define EXTI_PD     (0x14 / 4)

static void exti_irqs(GD32State *s)
{
    uint32_t on = s->exti[EXTI_PD] & s->exti[EXTI_INTEN];
    int i;

    for (i = 0; i < 5; i++) {
        qemu_set_irq(s->exti_irq[i], on >> i & 1);
    }
    qemu_set_irq(s->exti_irq[5], (on & 0x03e0) != 0);
    qemu_set_irq(s->exti_irq[6], (on & 0xfc00) != 0);
}

static uint16_t exti_levels(GD32State *s)
{
    uint16_t level = 0;
    int n;

    for (n = 0; n < 16; n++) {
        unsigned port = s->afio[(0x08 + 4 * (n / 4)) / 4] >> (4 * (n % 4)) & 15;

        if (port < s->nport) {
            level |= (port_levels(&s->port[port]) >> n & 1) << n;
        }
    }
    return level;
}

static void exti_look(GD32State *s)
{
    uint16_t level, rose, fell;

    if ((s->family != GD32_F303 && s->family != GD32_STM32F4) || !(s->exti[EXTI_RTEN] | s->exti[EXTI_FTEN])) {
        return;                     /* no such thing, or nobody watches (exti_write() looks afresh when somebody does) */
    }
    level = exti_levels(s);
    rose = level & ~s->exti_level & s->exti[EXTI_RTEN];
    fell = ~level & s->exti_level & s->exti[EXTI_FTEN];
    s->exti_level = level;
    if (rose | fell) {
        s->exti[EXTI_PD] |= rose | fell;
        exti_irqs(s);
    }
}

static void exti_write(GD32State *s, unsigned reg, uint32_t val)
{
    bool watched = s->exti[EXTI_RTEN] | s->exti[EXTI_FTEN];

    switch (reg / 4) {
    case EXTI_PD:
        s->exti[EXTI_PD] &= ~val;
        break;
    case EXTI_SWIEV:
        s->exti[EXTI_PD] |= val & 0xfffff;      /* an interrupt by software */
        break;
    default:
        s->exti[reg / 4] = val & 0xfffff;
        break;
    }
    if (!watched) {
        s->exti_level = exti_levels(s);         /* the levels as they stand are no edges */
    }
    exti_look(s);
    exti_irqs(s);
}

/* the same for an STM32F4 (stm32f4.c): the registers are the F1's; the lines' ports are SYSCFG's EXTICR, kept in afio[] */
uint32_t gd32_exti_read(GD32State *s, unsigned reg)
{
    return reg < 0x18 ? s->exti[reg / 4] : 0;
}

void gd32_exti_write(GD32State *s, unsigned reg, uint32_t val)
{
    if (reg < 0x18) {
        exti_write(s, reg, val);
    }
}

void gd32_exti_look(GD32State *s)
{
    exti_look(s);
}

/* a chip without a program whose model hears of its pins (gd32_sim()): the level the chip sees at `pin` (-1: nobody asks) */
static int sim_pin_level(GD32State *s, int pin)
{
    return s->sim_pin_seen ? port_levels(&s->port[pin / 16]) >> (pin % 16) & 1 : -1;
}

/* ... it is told when that level is not `was` any more */
static void sim_pin_look(GD32State *s, int pin, int was)
{
    if (was >= 0 && sim_pin_level(s, pin) != was) {
        s->sim_pin_seen(s->board, pin, !was);
    }
}

void gd32_set_pin(GD32State *s, int pin, int level)
{
    GD32Port *p = &s->port[pin / 16];
    uint16_t bit = 1 << (pin % 16);
    int was = sim_pin_level(s, pin);

    p->ext_drive = level < 0 ? p->ext_drive & ~bit : p->ext_drive | bit;
    p->ext_level = level > 0 ? p->ext_level | bit : p->ext_level & ~bit;
    exti_look(s);
    sim_pin_look(s, pin, was);
}

void gd32_set_idle(GD32State *s, int pin, int level)
{
    GD32Port *p = &s->port[pin / 16];
    uint16_t bit = 1 << (pin % 16);
    int was = sim_pin_level(s, pin);

    p->pulled |= bit;
    p->idle = level ? p->idle | bit : p->idle & ~bit;
    exti_look(s);
    sim_pin_look(s, pin, was);
}

/* the chip's own pull resistor on a pin: 1 up, 0 down, -1 none */
int gd32_pin_pull(GD32State *s, int pin)
{
    GD32Port *p = &s->port[pin / 16];
    int n = pin % 16;

    if (p->e230) {
        unsigned pud = (p->pud >> (2 * n)) & 3;

        return pud == 1 ? 1 : pud == 2 ? 0 : -1;
    }
    if (p->swj_held >> n & 1) {
        uint16_t up, down;

        gd32_swj_pulls(gd32_swj_cfg(s->afio[1]), pin / 16, &up, &down);
        return up >> n & 1 ? 1 : down >> n & 1 ? 0 : -1;
    }
    return ((p->ctl >> (4 * n)) & 0xf) == 8 ? p->octl >> n & 1 : -1;
}

int gd32_get_pin(GD32State *s, int pin)
{
    return port_levels(&s->port[pin / 16]) >> (pin % 16) & 1;
}

/*
 * ---- the debug port's pins (F303, F103: gd32_swj.h) ----
 * Kept as SWJ_CFG in bits 26:24 of afio[1] (AFIO_PCF0), which read as 0.  A chip without a program
 * of its own (gd32_sim()) has them free: it plays a program, and every program that uses them frees
 * them.  An Artery chip (at32.c) and the N32s are not modelled here.
 */
static bool swj_modelled(GD32State *s)
{
    return s->family == GD32_F303 && !s->at32;
}

static void swj_set(GD32State *s, uint32_t pcf0, bool program)
{
    static const char *const what[] = {
        [GD32_SWJ_FULL] = "JTAG and SWD on, all five pins the debug port's",
        [GD32_SWJ_NO_NJTRST] = "JTAG without NJTRST and SWD on: PB4 the program's",
        [GD32_SWJ_SWD_ONLY] = "JTAG off, SWD on: PA15, PB3 and PB4 the program's",
        [GD32_SWJ_OFF] = "JTAG and SWD off: PA13, PA14, PA15, PB3 and PB4 the program's",
    };
    unsigned cfg = gd32_swj_cfg(pcf0);
    int n, i;

    if (program && cfg != gd32_swj_cfg(s->afio[1])) {
        info_report("gd32: the program set AFIO_PCF0 SWJ_CFG to %u%u%u (%s)", cfg >> 2 & 1, cfg >> 1 & 1, cfg & 1, what[cfg]);
    }
    s->afio[1] = pcf0;
    for (n = 0; n < 2 && n < s->nport; n++) {
        GD32Port *p = &s->port[n];
        uint16_t held = gd32_swj_held(cfg, n), up = 0, down;

        if (held) {
            gd32_swj_pulls(cfg, n, &up, &down);
        }
        for (i = 0; program && i < 16; i++) {
            if ((p->swj_told & ~held) >> i & 1) {
                info_report("gd32: P%c%d is the program's now: it drives it as its registers say", 'A' + n, i);
            }
        }
        p->swj_told &= held;
        if (held != p->swj_held || up != p->swj_up) {
            p->swj_held = held;
            p->swj_up = up;
            port_changed(s, n);
        }
    }
    exti_look(s);
}

/* the program set a pin the debug port holds as an output: said once a pin, until the next reset */
static void swj_tell(GD32State *s, int n)
{
    GD32Port *p = &s->port[n];
    int i;

    for (i = 0; i < 16; i++) {
        if ((p->swj_held & ~p->swj_told) >> i & 1 && (p->ctl >> (4 * i)) & 3) {
            p->swj_told |= 1 << i;
            info_report("gd32: the program set P%c%d as an output, but the pin is still the debug port's (%s; AFIO_PCF0 "
                        "SWJ_CFG is %u%u%u): it does not drive it, as on the real chip",
                        'A' + n, i, gd32_swj_pin_role(n, i), gd32_swj_cfg(s->afio[1]) >> 2 & 1,
                        gd32_swj_cfg(s->afio[1]) >> 1 & 1, gd32_swj_cfg(s->afio[1]) & 1);
        }
    }
}

/* SWDIO and SWCLK reach the chip's SW-DP (an F303's program can have given them to its GPIO) */
static bool swj_sw_dp(GD32State *s)
{
    return !swj_modelled(s) || gd32_swj_sw_dp(gd32_swj_cfg(s->afio[1]));
}

static uint32_t gpio_read(GD32State *s, int n, unsigned reg)
{
    GD32Port *p = &s->port[n];

    switch (reg) {
    case 0x00: return p->ctl;
    case 0x04: return p->ctl >> 32;
    case 0x08: return port_levels(p);
    case 0x0c: return p->octl;
    }
    return 0;
}

static void gpio_write(GD32State *s, int n, unsigned reg, uint32_t val)
{
    GD32Port *p = &s->port[n];

    switch (reg) {
    case 0x00: p->ctl = deposit64(p->ctl, 0, 32, val); break;
    case 0x04: p->ctl = deposit64(p->ctl, 32, 32, val); break;
    case 0x0c: p->octl = val & 0xffff; break;
    case 0x10: p->octl = (p->octl | (val & 0xffff)) & ~(val >> 16); break;
    case 0x14: p->octl &= ~val; break;
    default: return;                            /* lock, speed */
    }
    if (reg < 0x08 && p->swj_held) {
        swj_tell(s, n);
    }
    port_changed(s, n);
    exti_look(s);
}

/* the F303's ports, for a chip of another family with the same layout (the N32G455: n32g4xx.c) */
uint32_t gd32_gpio_f303_read(GD32State *s, int n, unsigned reg)
{
    return gpio_read(s, n, reg);
}

void gd32_gpio_f303_write(GD32State *s, int n, unsigned reg, uint32_t val)
{
    gpio_write(s, n, reg, val);
}

/* the E230's ports: registers as in the STM32F0 */
uint32_t gd32_gpio_e230_read(GD32State *s, int n, unsigned reg)
{
    GD32Port *p = &s->port[n];

    switch (reg) {
    case 0x00: return p->mode;
    case 0x04: return p->omode;
    case 0x0c: return p->pud;
    case 0x10: return port_levels(p);
    case 0x14: return p->octl;
    }
    return 0;
}

void gd32_gpio_e230_write(GD32State *s, int n, unsigned reg, uint32_t val)
{
    GD32Port *p = &s->port[n];

    switch (reg) {
    case 0x00: p->mode = val; break;
    case 0x04: p->omode = val & 0xffff; break;
    case 0x0c:
        {
            uint32_t was = p->pud;
            uint16_t drive, level;
            int i;

            p->pud = val;
            /*
             * An H737's pin that the chip does not drive, and whose pull resistor changed: the
             * board is told again that the pin is let go, so that it can look at the pull
             * (gd32_pin_pull()) - what hangs on a trace shared with another chip sees it (the
             * K3's mainboard lets its end of the trace to the tool head go with the pull-up on).
             */
            port_drive(p, &drive, &level);
            for (i = 0; i < 16 && s->family == GD32_H737 && s->pin_out; i++) {
                if (((was ^ val) >> (2 * i) & 3) && !(drive >> i & 1)) {
                    s->pin_out(s->board, n * 16 + i, -1);
                }
            }
        }
        break;
    case 0x14: p->octl = val & 0xffff; break;
    case 0x18: p->octl = (p->octl | (val & 0xffff)) & ~(val >> 16); break;
    case 0x28: p->octl &= ~val; break;
    case 0x2c: p->octl ^= val & 0xffff; break;
    default: return;                            /* speed, lock, alternate functions */
    }
    port_changed(s, n);
}

/* ---- USART1 ---- */

#define US_RBNE     (1 << 5)
#define US_TC       (1 << 6)
#define US_TBE      (1 << 7)
/*
 * H737, the FIFO's register (+0xd0), as Creality's firmware uses it [its interrupt handler,
 * 0xa54 in the K3's mcu0 firmware as it runs]: it sends while (bits 24 or 25) and (bits 29 or
 * 31) are set, a byte to the data register at a time until bit 7 is set or nothing is left,
 * and then clears bits 29 and 31.  Read as: 24/25 "the sending FIFO is empty / below its
 * threshold", 29/31 the interrupt enables of those two, 7 "the sending FIFO is full" (the
 * names are inferred from that use and from GigaDevice's naming of the receiving side's bits;
 * we had no copy of the header).  Here a byte written is sent at once: the FIFO is always empty.
 */
#define US_FCS_TX_FLAGS (1u << 24 | 1u << 25)
/*
 * F303, "receiver timeout" (control register 3 at +0x80, the time at +0x84, status register 1
 * at +0x88): when the line has been still for so many bit times after a byte, a flag is set
 * and, if asked for, an interrupt comes.  The CFS nano's program ends every frame by it (0xe6
 * bit times, a millisecond): its receive routine takes a frame's bytes only until then, and
 * its reader thread looks at them only after [0x0800b594, 0x0800b7b4 in cfs4_326_000].
 * Only a whole chip (gd32_whole()) has it here.
 */
#define US_RTEN     (1 << 0)
#define US_RTIE     (1 << 4)
#define US_RTF      (1 << 11)
#define US_FCS_TX_IE    (1u << 29 | 1u << 31)

static void usart_update(GD32State *s)
{
    bool on = s->us_ctl[0] & (1 << 13);

    /* an H737's USART also asks for more to send through its FIFO's interrupts (us_fcs: 0 on the other chips) */
    qemu_set_irq(s->us_irq, on && ((s->us_ctl[0] & s->us_stat & (US_RBNE | US_TC | US_TBE)) || (s->us_fcs & US_FCS_TX_IE) ||
                                   ((s->us_ctl3 & US_RTEN) && (s->us_ctl3 & US_RTIE) && (s->us_stat1 & US_RTF))));
}

static void rcu_changed(GD32State *s);
static void gd32_cpu_gate(GD32State *s);
static void dbg_power_lost(GD32State *s);
static void dbg_at_reset(GD32State *s);

/*
 * ---- Creality's boot loader ----
 * In the first 12 KiB of the chip's flash, in front of the program (at 0x08003000): it runs at
 * every reset of the chip - power, the reset line, the program's own reset request (Klipper's
 * "reset" command, so FIRMWARE_RESTART too) - and starts the program.  Read out of a real K1
 * mainboard's chip (mcu0_120_G32) and disassembled: docs/gd32-bootloader.md.  The other chips'
 * loaders (the K1's nozzle and bed chips, the other boards' chips) are not read: they are taken
 * to work as that one, each with its own ID.  The loader's code is Creality's and in no file of
 * ours; what it does is played here, its protocol in chip_loaders.c.inc (CrLoader):
 *   - while it runs the processor does not: it starts at the program's entry when the loader
 *     jumps there;
 *   - it waits about 16 s (BOOT_WAIT_NS, the chip's own time) for the printer's handshake, 0x75,
 *     and drops every other byte.  None: it starts the program, if the program counts as one
 *     ('_' at 0x204 and 0x208), and waits for ever if not.  Creality's S13mcu_update counts on
 *     the chips still being in that window when it runs; it resets none of them.  A chip without
 *     a program (simulated) has the program it stands for in that place: gd32_sim_program();
 *   - after the handshake it takes commands until 02 fd, and never times out;
 *   - the jump: the stack pointer from the program's vector table plus 8 (a compiler epilogue
 *     of the loader's that runs after it set MSP: Klipper's own reset handler sets SP before
 *     it pushes anything), no reset of anything: the clock at the loader's 120 MHz, the line's
 *     USART on at 115 200, SysTick and the interrupts as after the reset;
 *   - on the K1 mainboard (the loaders mcu0_110_G32, mcu0_120_G32 and mcu0_200_G32: the K1
 *     firmware folder's three) it drives PC7 and PB0 high while it runs - PB0 is the case
 *     light, so a K1's light is on from power-on until Klipper takes the pin.  Read in
 *     mcu0_120_G32 only; the other boards' pin lists are not known, nothing is driven there.
 * Not played: the loader listens on USART0 (PA9/PA10) as well as on USART1 until one of them
 * has the handshake; this model has the one line, USART1's.  Uploads are written into the
 * program's area page by page over what is there, and into the chip's file at once (its
 * `.partial` mark stands while an upload runs and goes when the length has all come: the
 * launcher's history of programs, flashhist.rs), so an upload cut off leaves the new pages
 * before the old ones, as a real chip has them - and the chip starts that mix if its first
 * page counts.
 *
 * LESS FAITHFUL, opt-in (the machine's boot-fast=on, the printer's setting `fast_restart`, off
 * unless chosen): at a reset the chip's own program asked for (SYSRESETREQ: Klipper's "reset"
 * command, so FIRMWARE_RESTART; a simulated chip's "reset" command) the loader does not wait
 * its 16 s: it starts the program at once, if the program counts as one.  Nothing handshakes
 * in that window on the printers (their S13mcu_update runs once, after power-on, and resets no
 * chip), so only the wait goes.  Every other reset - power, the reset line, the launcher's -
 * has the whole window, with or without it.
 */
#define BOOT_WAIT_NS    (16 * NANOSECONDS_PER_SECOND)   /* the handshake's window: "> 15000 ms" of a clock of whole seconds */
#define BOOT_QUIET_NS   NANOSECONDS_PER_SECOND          /* the silence that ends a frame (the same clock, restarted at each byte) */
#define BOOT_GO_NS      NANOSECONDS_PER_SECOND          /* from 02 fd's answer to the jump */
#define BOOT_BAUD       115200

static void boot_put(GD32State *s, const uint8_t *data, size_t len)
{
    if (s->us_tx_len + len <= sizeof(s->us_tx)) {
        memcpy(s->us_tx + s->us_tx_len, data, len);
        s->us_tx_len += len;
    }
    qemu_bh_schedule(s->us_tx_bh);
}

static void boot_out(void *chip, const uint8_t *data, unsigned len)
{
    boot_put(chip, data, len);
}

static uint8_t *boot_app(GD32State *s, uint64_t *size)
{
    *size = memory_region_size(&s->flash) - GD32_APP_OFFSET;
    return (uint8_t *)memory_region_get_ram_ptr(&s->flash) + GD32_APP_OFFSET;
}

static void boot_read(void *chip, uint32_t at, uint8_t *data, unsigned len)
{
    uint64_t size;
    const uint8_t *app = boot_app(chip, &size);
    unsigned i;

    for (i = 0; i < len; i++) {
        data[i] = at + i < size ? app[at + i] : 0xff;
    }
}

/* a chunk into the program's area, over what is there; and into the chip's file at once (chip_flash_part()) */
static bool boot_write(void *chip, uint32_t at, const uint8_t *data, unsigned len)
{
    GD32State *s = chip;
    uint64_t size;
    uint8_t *app = boot_app(s, &size);
    bool kept = true;

    if ((uint64_t)at + len > size) {
        return false;                               /* past the flash's end */
    }
    memcpy(app + at, data, len);
    if (at < 8 && !s->creality_chip) {
        memcpy(memory_region_get_ram_ptr(&s->flash), app, 8);     /* (the two words a reset reads: gd32_load_app()) */
    }
    s->boot_extent = MAX(s->boot_extent, at + len);
    if (!at) {
        info_report("Creality's loader: a new program is coming in");
    }
    if (s->boot_flash_path) {
        /* the first chunk: the file anew, all that the program's area holds now; then each chunk in its place */
        kept = at ? chip_flash_part(s->boot_flash_path, at, data, len, false)
                  : chip_flash_part(s->boot_flash_path, 0, app, s->boot_extent, true);
    }
    if (!kept) {
        warn_report("Creality's loader: the chip's flash could not be kept in %s", s->boot_flash_path);
    }
    return true;
}

/* the length has all come (20 df): the file whole, in one step, and the mark gone */
static void boot_done(void *chip)
{
    GD32State *s = chip;
    g_autoptr(GError) err = NULL;
    g_autofree char *mark = NULL;
    uint64_t size;
    const uint8_t *app = boot_app(s, &size);

    info_report("Creality's loader: a new program of %u bytes was written", s->boot_cr->at);
    if (!s->boot_flash_path) {
        return;
    }
    if (!g_file_set_contents(s->boot_flash_path, (const char *)app, s->boot_extent, &err)) {
        warn_report("Creality's loader: the chip's flash could not be kept in %s: %s", s->boot_flash_path, err->message);
        return;
    }
    mark = g_strconcat(s->boot_flash_path, ".partial", NULL);
    g_unlink(mark);
}

/* the pins it drives while it runs: high, push-pull outputs (its list "PC7,PB0") */
void gd32_boot_pins(GD32State *s)
{
    static const char *const k1[] = { "mcu0_110_G32", "mcu0_120_G32", "mcu0_200_G32" };
    unsigned i;

    for (i = 0; s->boot_have && s->boot && i < ARRAY_SIZE(k1); i++) {
        if (!memcmp(s->boot_cr->id, k1[i], 12)) {
            gd32_sim_pin(s, GD32_PIN('C', 7), 1, false);
            gd32_sim_pin(s, GD32_PIN('B', 0), 1, false);
        }
    }
}

/* (as after a reset of the chip; own: one its program asked for) */
static void boot_start(GD32State *s, bool own)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    cr_reset(s->boot_cr);
    s->boot = true;
    s->boot_t0 = now;
    timer_del(s->boot_quiet_timer);
    timer_del(s->boot_go_timer);
    /* (boot-fast=on, less faithful: no window after the program's own reset, where there is a program to start) */
    s->boot_skipped = s->boot_fast && own && cr_valid(s->boot_cr);
    timer_mod(s->boot_wait_timer, now + (s->boot_skipped ? 0 : BOOT_WAIT_NS));
    if (!s->sim_rx && s->family == GD32_F303) {
        /* (an F303's loader, as read; an E230's - the K1's bed chip - is not known)
         * its clock: the crystal's 8 MHz / 2 * 30 = 120 MHz on the PLL, AHB / 1, APB1 / 2, APB2 / 1 */
        s->rcu[0x00 / 4] = 0x83 | 3 << 16 | 3 << 24;
        s->rcu[0x04 / 4] = 2 | 2 << 2 | 4 << 8 | 1 << 16 | 1 << 17 | 13 << 18 | 1 << 27;
        if (s->whole) {
            rcu_changed(s);
        }
        /* its line's USART on, at 115 200 (the program finds it so) */
        s->us_baud = (s->us_clk + BOOT_BAUD / 2) / BOOT_BAUD;
        s->us_ctl[0] = 1 << 13 | 1 << 3 | 1 << 2;
        usart_update(s);
    } else if (!s->sim_rx && s->family == GD32_E230) {
        /* an E230's loader speaks on the same line at the same rate, so its USART is on as well; its clock is not known (the model's stays) */
        s->us_baud = (s->us_clk + BOOT_BAUD / 2) / BOOT_BAUD;
        s->us_ctl[0] = 1 << 13 | 1 << 3 | 1 << 2;
        usart_update(s);
    }
    gd32_boot_pins(s);
}

void gd32_boot_again(GD32State *s)
{
    if (s->boot_have && !s->ctl_off && !s->board_held) {
        boot_start(s, true);
    }
}

void gd32_boot_fast(GD32State *s, bool on)
{
    s->boot_fast = on;
}

/* the loader waits for the printer's handshake, and its 16 s run (the board's watch is told: printer_boards.c kw_tick()) */
bool gd32_boot_waiting(GD32State *s)
{
    return s->boot_have && s->boot && s->boot_cr->phase == CR_WAIT && timer_pending(s->boot_wait_timer);
}

static void boot_stop(GD32State *s)
{
    s->boot = false;
    timer_del(s->boot_quiet_timer);
    timer_del(s->boot_wait_timer);
    timer_del(s->boot_go_timer);
}

/* the program's start, as the loader jumps: SP from its vector table + 8, PC its entry, nothing reset */
static void boot_go_cpu(CPUState *cs, run_on_cpu_data data)
{
    GD32State *s = data.host_ptr;
    ARMCPU *cpu = ARM_CPU(cs);
    uint64_t size;
    const uint8_t *app = boot_app(s, &size);
    uint32_t sp = ldl_le_p(app), pc = ldl_le_p(app + 4);

    tb_flush__exclusive_or_serial();                /* (code translated from what was there before an upload) */
    cpu->env.regs[13] = sp + 8;
    cpu->env.regs[15] = pc & ~1u;
    cpu->env.thumb = pc & 1;                        /* (an even entry faults at once, as on the chip) */
    cs->halted = 0;
    arm_set_cpu_power_state(cpu, PSCI_ON);
}

static void boot_go(GD32State *s, const char *why)
{
    boot_stop(s);
    info_report("Creality's loader: the program starts (%s)", why);
    if (s->sim_rx) {
        if (s->sim_go) {
            s->sim_go(s->board);            /* a chip without a program: its model starts now, its clock at 0 */
        }
        return;
    }
    async_safe_run_on_cpu(CPU(s->armv7m.cpu), boot_go_cpu, RUN_ON_CPU_HOST_PTR(s));
}

/* what the loader asked for after a byte or a silence */
static void boot_then(GD32State *s, int what)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (what == CR_SHOOK) {
        timer_del(s->boot_wait_timer);
        info_report("Creality's loader: the printer's handshake came %.1f s after the chip's start", (now - s->boot_t0) / 1e9);
    } else if (what == CR_GO) {
        timer_mod(s->boot_go_timer, now + BOOT_GO_NS);
    }
    if (s->boot && cr_pending(s->boot_cr)) {
        timer_mod(s->boot_quiet_timer, now + BOOT_QUIET_NS);
    } else {
        timer_del(s->boot_quiet_timer);
    }
}

static void boot_byte(GD32State *s, uint8_t b)
{
    if (s->dbg_halted) {
        return;                         /* the core is halted by the debug port: the loader's code does not run */
    }
    boot_then(s, cr_byte(s->boot_cr, b));
}

static void boot_quiet(void *opaque)
{
    GD32State *s = opaque;

    if (s->boot) {
        boot_then(s, cr_quiet(s->boot_cr));
    }
}

static void boot_wait_over(void *opaque)
{
    GD32State *s = opaque;

    if (!s->boot || s->boot_cr->phase != CR_WAIT) {
        return;
    }
    if (cr_valid(s->boot_cr)) {
        boot_go(s, s->boot_skipped ? "its own reset, and boot-fast=on: the 16 s for a handshake are skipped (less faithful)"
                                   : "no handshake within 16 s");
    } else {
        warn_report("Creality's loader: no handshake within 16 s, and no program that counts as one: it waits for the printer");
    }
}

static void boot_go_now(void *opaque)
{
    GD32State *s = opaque;

    if (s->boot && s->boot_cr->phase == CR_GOING) {
        boot_go(s, "02 fd");
    }
}

/* the loader's own ID: the one given, or the firmware file's first 12 characters */
static void boot_id(GD32State *s)
{
    memcpy(s->boot_cr->id, s->boot_hw[0] ? s->boot_hw : s->boot_version, 12);
}

void gd32_boot_loader(GD32State *s, const char *version)
{
    size_t n = strlen(version);
    CrLoader *l = g_new0(CrLoader, 1);

    memset(s->boot_version, '0', sizeof(s->boot_version));
    memcpy(s->boot_version, version, MIN(n, sizeof(s->boot_version)));
    l->chip = s;
    l->out = boot_out;
    l->read = boot_read;
    l->write = boot_write;
    l->done = boot_done;
    l->relay = s->u2_line != NULL;      /* (04, 05: a drive behind the chip, the K2's nozzle) */
    s->boot_cr = l;
    boot_id(s);
    cr_reset(l);
    s->boot_quiet_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, boot_quiet, s);
    s->boot_wait_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, boot_wait_over, s);
    s->boot_go_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, boot_go_now, s);
    s->boot_have = true;
    gd32_cpu_gate(s);                   /* the processor waits for the loader's jump from every reset */
}

/*
 * A chip without a program (simulated) stands for a program all the same: the file its model
 * speaks by.  A real chip has that program in its flash behind the loader, and the loader looks
 * there: for the version it says (00), for whether there is a program to start (02, and by
 * itself after the 16 s without a handshake - a chip no script of the printer speaks to, the
 * Ender-5 Max's leveling chip, starts only so), and an upload goes over it page by page.  So the
 * file's bytes go into the program's area; nothing runs them.  false: larger than the area,
 * which is left empty (the loader then finds no program, as in such a chip).
 */
bool gd32_sim_program(GD32State *s, const uint8_t *prog, size_t len)
{
    uint64_t size;
    uint8_t *app = boot_app(s, &size);

    memset(app, 0xff, size);
    s->boot_extent = 0;
    if (len > size) {
        return false;
    }
    memcpy(app, prog, len);
    s->boot_extent = len;
    return true;
}

void gd32_boot_loader_writable(GD32State *s, const char *hw, const char *flash_path)
{
    if (hw && *hw) {
        g_strlcpy(s->boot_hw, hw, sizeof(s->boot_hw));
        boot_id(s);
    }
    if (flash_path && *flash_path) {
        g_autofree char *area = g_strconcat(flash_path, LOADER_AREA_SUFFIX, NULL);
        g_autofree char *data = NULL;
        gsize len;

        s->boot_flash_path = g_strdup(flash_path);
        /* the loader's own area, if the debug port has ever written it (fmc_keep_now()) */
        if (s->creality_chip && g_file_get_contents(area, &data, &len, NULL) && len == GD32_APP_OFFSET) {
            memcpy(memory_region_get_ram_ptr(&s->flash), data, len);
            info_report("the chip's first 12 KiB (the loader's area) are %s's", area);
        }
    }
}

static void usart_hold_run(GD32State *s);
static void usart_hold_soon(GD32State *s);

/*
 * A whole chip's USART1 takes what comes from the other end at once and keeps it: the bytes
 * reach the firmware one after another, each a byte's time after the one before, in the
 * machine's time.  (Taken from the socket a byte at a time, as below, two bytes of one frame
 * can be a millisecond apart in the machine's time when the emulator is busy - and to the
 * CFS nano's program a millisecond of silence is the end of a frame.)
 */
static void usart_feed(GD32State *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t bit = s->us_baud && s->us_clk ? (int64_t)(s->us_baud & 0xffff) * NANOSECONDS_PER_SECOND / s->us_clk : 4340;

    if (!s->rxq_len) {
        return;
    }
    if ((s->us_ctl[0] & (1 << 13 | 1 << 2)) != (1 << 13 | 1 << 2)) {
        s->rxq_len = 0;                     /* nobody listens: lost */
        return;
    }
    if (now < s->us_rx_free_at) {
        timer_mod(s->us_rx_timer, s->us_rx_free_at);
        return;
    }
    if (s->us_stat & US_RBNE) {
        return;                             /* the last one has not been read: usart_read() comes back here */
    }
    s->us_rx = s->rxq[s->rxq_head];
    s->rxq_head = (s->rxq_head + 1) % sizeof(s->rxq);
    s->rxq_len--;
    s->us_stat |= US_RBNE;
    s->us_rx_free_at = now + 10 * bit;
    timer_mod(s->us_rx_timer, s->us_rx_free_at);
    if (s->us_ctl3 & US_RTEN) {
        timer_mod(s->us_rt_timer, s->us_rx_free_at + (s->us_rt & 0xffffff) * bit);
    }
    usart_update(s);
    if (sizeof(s->rxq) - s->rxq_len == 1) {
        usart_hold_run(s);
    }
}

/* how many bytes the USART can take now */
static int usart_can_take(GD32State *s)
{
    if (s->whole && !s->sim_rx) {       /* (simulated: as any chip without a program, below) */
        return sizeof(s->rxq) - s->rxq_len;
    }
    if (s->n32 && n32_line_open(s)) {
        return 1;                   /* FlashForge's boot stage has the line (n32g4xx.c) */
    }
    if (s->h7 && gd32h737_rom_open(s)) {
        return 1;                   /* the chip's ROM loader has it (gd32h737.c) */
    }
    if (s->boot) {
        return 1;
    }
    if (s->us_paced && qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) < s->us_rx_free_at) {
        return 0;                   /* the next byte is still on its way (usart_rx_timer) */
    }
    if (s->sim_rx) {
        return 1;
    }
    return (s->us_ctl[0] & (1 << 13 | 1 << 2)) == (1 << 13 | 1 << 2) && !(s->us_stat & US_RBNE);
}

/*
 * The line's speed (gd32_line_rate()).  Without it a byte the printer's system writes is in
 * the chip at once, whatever was written before it.  Klipper reckons when each of its
 * messages will have gone down the line at the baud rate, and takes the chip's clock from when
 * it thinks a message was sent and when the answer came: with the line busy (a resonance
 * test: half its capacity for seconds) answers came "before the question" - Klipper's
 * statistics showed round trips of -0.1 s - its idea of the chip's clock wandered by tens of
 * milliseconds, and it filled the chip's queue of moves past its end ("Move queue overflow").
 * With it, a byte takes its ten bits' time, and the next one cannot come before.
 * The bit rate is the register's divider of the clock this USART runs on (us_clk): 60 MHz in
 * an F303 clocked as Creality's firmware does it (260: 230400), 150 MHz in an H737 (651), 72 MHz
 * in an E230 (its USART0 on APB2 at the CPU's clock: Creality's and Kalico's firmware write 313
 * for 230400).  A simulated chip (gd32_sim()) has no firmware to set the divider: gd32_sim_baud()
 * gives it the dictionary's rate, and its model gets each byte when the byte has come.
 */
static void usart_rx_timer(void *opaque)
{
    GD32State *s = opaque;

    if (s->whole && !s->sim_rx) {
        usart_feed(s);
        return;
    }
    usart_hold_run(s);
}

void gd32_line_rate(GD32State *s, bool on)
{
    s->us_paced = on && s->us_clk;
}

/* bytes from the other end reach the USART */
static void usart_take(GD32State *s, const uint8_t *buf, int size)
{
    if (s->ctl_off || s->board_held) {
        return;                     /* a chip without power, or held in reset, hears nothing */
    }
    s->ctl_rx += size;
    if (s->line_bytes) {
        s->line_bytes(s->board, true, buf, size);
    }
    if (s->n32 && n32_line_byte(s, buf[0])) {
        return;
    }
    if (s->h7 && gd32h737_rom_byte(s, buf[0])) {
        return;
    }
    if (s->whole && !s->sim_rx) {       /* (a whole chip without a program, an AT32F403A simulated: its model takes the bytes, below) */
        int i;

        for (i = 0; i < size && !s->us_cut && s->rxq_len < sizeof(s->rxq); i++) {    /* (cut: the cable is out) */
            s->rxq[(s->rxq_head + s->rxq_len++) % sizeof(s->rxq)] = buf[i];
        }
        usart_feed(s);
        return;
    }
    if (s->boot_have && s->boot) {
        boot_byte(s, buf[0]);           /* Creality's loader runs: the line is its (the program has not started) */
        return;
    }
    if (s->us_paced && s->us_baud && s->sim_rx) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        /* (usart_can_take() gives a simulated chip one byte at a time while the line is paced) */
        s->us_rx_free_at = MAX(s->us_rx_free_at, now) + (int64_t)size * (s->us_baud & 0xffff) * 10 * NANOSECONDS_PER_SECOND / s->us_clk;
        timer_mod(s->us_rx_timer, s->us_rx_free_at);
    }
    if (s->sim_rx) {
        s->sim_rx(s->board, buf, size);     /* a chip without a program: the bytes are its model's (gd32_sim()) */
        return;
    }
    if (s->us_paced && s->us_baud) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        s->us_rx_free_at = MAX(s->us_rx_free_at, now) + (int64_t)(s->us_baud & 0xffff) * 10 * NANOSECONDS_PER_SECOND / s->us_clk;
        timer_mod(s->us_rx_timer, s->us_rx_free_at);
    }
    s->us_rx = buf[0];
    s->us_stat |= US_RBNE;
    usart_update(s);
}

/*
 * A byte from the other end is not in the chip before the chip's time has reached the moment
 * the byte came.  The printer's board runs by the host's time; a chip's emulator keeps to it
 * too, but falls behind now and then - milliseconds on a busy host, tens of them when the host
 * stops the emulator for a while - and runs to catch up.  Until 2026-12-03 a byte was handed
 * to the chip the moment the host delivered it: to a chip that was behind, a message from its
 * future.  Klipper sends a move for a stepper no sooner than its reckoning of the chip's clock
 * says the chip has a free place in its queue of moves (steppersync.c: there is no spare
 * place, only the time the message takes on the line), so at a full queue - a vibration
 * measurement, any long dense stream of steps - a chip that was behind by more than that
 * margin got the move before the place was free: "Move queue overflow" (seen on the Snapmaker
 * U1's main chip, 1024 places: the chip 26 ms behind at the moment; the K1 family's sweeps
 * before it).  The same early delivery bent Klipper's reckoning of the chip's clock (a
 * get_clock answered with a clock that was behind).
 *   So each byte is kept with the host's (slowed) time of its coming, and reaches the USART
 * when the machine's time is there - at once when the emulator is not behind, which is nearly
 * always.  It costs no time: a chip that is behind is running as fast as it can to that very
 * moment.  SCRIBBLER_LINE_HOLD=0 hands bytes over as they come, as before.
 */
static void usart_hold_run(GD32State *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (s->hq_busy) {
        return;
    }
    s->hq_busy = true;
    while (s->hq_len) {
        uint8_t run[256];
        int n = 0, room;

        if (s->hq_at[s->hq_head] > now) {
            timer_mod(s->hq_timer, s->hq_at[s->hq_head]);
            break;
        }
        room = MIN(usart_can_take(s), (int)sizeof(run));
        if (room <= 0) {
            break;                          /* the USART is not ready: whoever makes it so comes back here */
        }
        while (n < room && s->hq_len && s->hq_at[s->hq_head] <= now) {
            run[n++] = s->hq[s->hq_head];
            s->hq_head = (s->hq_head + 1) % sizeof(s->hq);
            s->hq_len--;
        }
        usart_take(s, run, n);
    }
    s->hq_busy = false;
    if (s->hq_len < sizeof(s->hq)) {
        qemu_chr_fe_accept_input(&s->chr);
    }
}

static void usart_hold_timer(void *opaque)
{
    usart_hold_run(opaque);
}

/*
 * The firmware has read a byte: the next one that waits here comes half a byte's time later,
 * not within the read.  (A handler that reads the byte and then clears the flag - the K1's bed
 * chip - would clear the next byte's flag with it: seen as that chip's line losing a byte in
 * every few, "Lost communication with MCU 'leveling_mcu'".  Taken straight from the socket, as
 * it was before bytes were kept here, the next byte came with the main loop's next turn.)
 */
static void usart_hold_soon(GD32State *s)
{
    if (s->hq_len) {
        int64_t bit = s->us_baud && s->us_clk ? (int64_t)(s->us_baud & 0xffff) * NANOSECONDS_PER_SECOND / s->us_clk : 4340;

        timer_mod(s->hq_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 5 * bit);
    } else {
        qemu_chr_fe_accept_input(&s->chr);
    }
}

static int usart_can_receive(void *opaque)
{
    GD32State *s = opaque;

    return sizeof(s->hq) - s->hq_len;
}

static void usart_receive(void *opaque, const uint8_t *buf, int size)
{
    GD32State *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t at = s->hq_off ? now : MAX(now, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL_RT));
    int i;

    /*
     * The other end hands a byte over when it starts to send it; the chip has it when its
     * stop bit has come, ten bits later at the line's rate.  Without this a loader's (or a
     * program's) answer to a one-byte request was back at the board before the request could
     * have left it: 80 us after a 0x75 that takes 87 us on the wire.  For every chip on this
     * USART model, the loaders' models (chip_loaders.c.inc, the E230's) and simulated chips too.
     */
    if (!s->hq_off) {
        int64_t bit = s->us_baud && s->us_clk ? MAX((int64_t)(s->us_baud & 0xffff) * NANOSECONDS_PER_SECOND / s->us_clk, 1) : 8681;

        at += 10 * bit;
    }

    if (at > now) {
        s->hq_held += size;
        s->hq_longest = MAX(s->hq_longest, at - now);
    }
    for (i = 0; i < size && s->hq_len < sizeof(s->hq); i++) {
        unsigned to = (s->hq_head + s->hq_len++) % sizeof(s->hq);

        s->hq[to] = buf[i];
        s->hq_at[to] = at;
    }
    usart_hold_run(s);
}

static void usart_rt_expired(void *opaque)
{
    GD32State *s = opaque;

    s->us_stat1 |= US_RTF;
    usart_update(s);
}

static uint32_t usart_read(GD32State *s, unsigned reg)
{
    switch (reg) {
    case 0x00:
        if (s->us_stat & US_TC) {
            s->us_tc_seen = true;           /* (the first half of clearing it: usart_poll_send()) */
        }
        return s->us_stat;
    case 0x04:
        {
            uint8_t byte = s->us_rx;

            s->us_stat &= ~US_RBNE;
            usart_update(s);
            if (s->whole) {
                /*
                 * The next byte not before half a byte's time from now.  A handler reads a byte and
                 * then clears the flag (the CFS nano's program does); a byte that came in between
                 * would be lost - on a chip that takes a byte's time over it, and here when the
                 * emulator was a little late with the handler.
                 */
                int64_t bit = s->us_baud && s->us_clk ? (int64_t)(s->us_baud & 0xffff) * NANOSECONDS_PER_SECOND / s->us_clk : 4340;

                s->us_rx_free_at = MAX(s->us_rx_free_at, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 5 * bit);
                usart_feed(s);
            } else {
                usart_hold_soon(s);
            }
            return byte;
        }
    case 0x08:
        return s->us_baud;
    case 0x0c: case 0x10: case 0x14:
        return s->us_ctl[(reg - 0x0c) / 4];
    case 0x80:
        return s->us_ctl3;
    case 0x84:
        return s->us_rt;
    case 0x88:
        return s->us_stat1;
    }
    return 0;
}

/*
 * What the chip sends is kept until the other end takes it.  A write that gives up when the
 * socket is full for a moment (each byte is a packet of its own to a Unix socket; a few
 * hundred of them waiting fill it) lost bytes out of the middle of Klipper's messages: the
 * pad retransmitted, fell seconds behind and the firmware shut down with "Stepper too far in
 * past" ten minutes into a print.  Bytes are dropped only when 64 KiB are waiting - nobody
 * is listening then, and the emulator must not wait for that.
 */
static void usart_tx_flush(GD32State *s);

static gboolean usart_tx_ready(void *do_not_use, GIOCondition cond, void *opaque)
{
    GD32State *s = opaque;

    s->us_tx_watch = 0;
    usart_tx_flush(s);
    return G_SOURCE_REMOVE;
}

static void usart_tx_flush(GD32State *s)
{
    if (s->ctl_off || s->board_held) {
        s->us_tx_len = 0;           /* a chip without power, or held in reset, says nothing */
    }
    if (s->h7 && gd32h737_rom_open(s)) {
        s->us_tx_len = 0;           /* nor does the program of one held in reset or in its ROM loader (which speaks for itself) */
    }
    while (s->us_tx_len) {
        int n = qemu_chr_fe_write(&s->chr, s->us_tx, s->us_tx_len);

        if (n <= 0) {
            if (!s->us_tx_watch) {
                s->us_tx_watch = qemu_chr_fe_add_watch(&s->chr, G_IO_OUT | G_IO_HUP, usart_tx_ready, s);
                if (!s->us_tx_watch) {
                    s->us_tx_len = 0;           /* nothing connected that could ever take it */
                }
            }
            return;
        }
        s->ctl_tx += n;
        s->us_tx_len -= n;
        memmove(s->us_tx, s->us_tx + n, s->us_tx_len);
    }
}

static void usart_tx_bh(void *opaque)
{
    GD32State *s = opaque;

    if (!s->us_tx_watch) {
        usart_tx_flush(s);
    }
}

static void usart_send(GD32State *s, uint8_t ch);

/*
 * Sending by watching the flags, on one of Creality's chips.  The data register is a buffer of
 * one byte in front of the shift register [GD32F30x User Manual 17.3.3 and USART_STAT0]:
 *   - a byte written goes to the shift register when that is free, and TBE is set again; one
 *     written while the buffer still holds a byte replaces it;
 *   - TC is set when a byte has left and none waits ("if the TBE bit has been set, this bit is
 *     set when the transmission of current data is complete"), and it is set after a reset;
 *   - an F303 clears TC by "reading the USART_STAT0 register and then writing the USART_DATA
 *     register" (or by writing 0 to it); a write without that read leaves it set.  An E230
 *     has the same sequence [GD32E23x User Manual Rev 1.0, 16.3.3: "This bit can be cleared by
 *     a software sequence: reading the USART_STAT register and then writing the USART_TDATA
 *     register"] beside TCC in USART_INTC, which is all its register table names (USART_STAT
 *     bit 6); the two places of the manual do not agree, and both ways clear it here.
 * So a program that waits for TC between its bytes sends them one by one - if TC was cleared;
 * and one started by Creality's loader, which leaves TC set, loses its first byte unless it
 * reads the status first: the second write comes within nanoseconds and replaces the first in
 * the buffer (seen on a real mainboard chip by the nocry project).
 * Not from the manual: how long a byte waits in the buffer before a free shift register takes
 * it - taken as one sample time, a sixteenth of a bit.
 * Only for a program that has neither transmit interrupt on: Klipper sends from its interrupt
 * and never looks at these flags, and its bytes go out at once as before (usart_send()).
 */
static bool usart_polled(GD32State *s)
{
    return s->creality_chip && !s->sim_rx && !(s->us_ctl[0] & (US_TC | US_TBE));
}

static int64_t usart_bit_ns(GD32State *s)
{
    return s->us_baud && s->us_clk ? MAX((int64_t)(s->us_baud & 0xffff) * NANOSECONDS_PER_SECOND / s->us_clk, 1) : 8681;
}

static void usart_shift(void *opaque)
{
    GD32State *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (s->us_sh_busy && now >= s->us_sh_until) {
        s->us_sh_busy = false;
    }
    if (!s->us_sh_busy && s->us_buf_full) {
        s->us_buf_full = false;
        s->us_sh_busy = true;
        s->us_sh_until = now + 10 * usart_bit_ns(s);       /* start, 8 data, stop */
        s->us_stat |= US_TBE;
        usart_send(s, s->us_buf);
        timer_mod(s->us_sh_timer, s->us_sh_until);
    } else if (!s->us_sh_busy) {
        s->us_stat |= US_TC;
    } else {
        timer_mod(s->us_sh_timer, s->us_sh_until);
    }
    usart_update(s);
}

/* a write of the data register: it clears TC if a read of the status saw it set */
static void usart_poll_send(GD32State *s, uint8_t ch)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!(s->us_ctl[0] & (1 << 3))) {
        return;                             /* the transmitter is off */
    }
    if (s->us_tc_seen) {
        s->us_stat &= ~US_TC;
    }
    s->us_tc_seen = false;
    if (s->us_buf_full) {
        s->us_tx_lost++;
        if (s->us_tx_lost == 1) {
            warn_report("the chip's program wrote a byte to its serial port while the one before had not left the data register: that one is lost");
        }
    }
    s->us_buf = ch;
    s->us_stat &= ~US_TBE;
    if (!s->us_buf_full) {
        s->us_buf_full = true;
        if (!s->us_sh_busy) {
            timer_mod(s->us_sh_timer, now + MAX(usart_bit_ns(s) / 16, 1));
        }
    }
}

static void usart_send(GD32State *s, uint8_t ch)
{
    if (s->boot || s->us_cut || s->ctl_off || s->board_held) {     /* (without power, held in reset) */
        return;                     /* the boot loader has the line; or the cable is out */
    }
    if (s->h7 && gd32h737_rom_open(s)) {
        return;                     /* held in reset, or its ROM loader has the line: a real chip's program does not run then */
    }
    if (s->us_ctl[0] & (1 << 3)) {
        /* sent at once as far as the chip is concerned: the register is free again */
        if (s->us_tx_len < sizeof(s->us_tx)) {
            s->us_tx[s->us_tx_len++] = ch;
        }
        if (s->line_bytes) {
            s->line_bytes(s->board, false, &ch, 1);
        }
        s->us_sent++;
        qemu_bh_schedule(s->us_tx_bh);
    }
}

/*
 * ---- a chip without a program ----
 * A simulated controller chip (klipper_sim.c.inc, through printer_boards.c): nothing runs in
 * the processor; a model of the firmware has the chip's line to the printer's computer and
 * its pins.  The line is USART1's as above - the boot loader played on it, the hold of bytes
 * that came before the machine's time had reached them, the tap for the deadline watch - and
 * what would go to the firmware goes to `rx`, a byte at a time.
 */
void gd32_sim(GD32State *s, void (*rx)(void *board, const uint8_t *buf, int size))
{
    s->sim_rx = rx;
}

/* the line's rate for a chip without a program, which sets no divider of its own (gd32_line_rate()): of the USART's clock now */
static void sim_divider(GD32State *s)
{
    if (s->sim_rx && s->sim_baud && s->us_clk) {
        s->us_baud = (s->us_clk + s->sim_baud / 2) / s->sim_baud;
    }
}

/*
 * The line's rate and the clock of a chip without a program, from its model's dictionary
 * (SERIAL_BAUD, CLOCK_FREQ).  A whole chip (gd32_whole()) has the clock its program would set
 * (no program sets its RCU: it would stay on the 8 MHz it starts on), so its clock and its
 * USART's are the model's from now and at every reset (whole_reset()); the divider is reckoned
 * from the clock the USART has.
 */
void gd32_sim_baud(GD32State *s, uint32_t baud, uint32_t hz)
{
    s->sim_baud = baud;
    s->sim_hz = hz;
    if (s->whole && hz) {
        if (s->st_timer) {
            gd32_set_hz(s, hz);
        } else {
            s->hz = hz;
        }
        s->us_clk = hz;
    }
    sim_divider(s);
}

/* the model's bytes whose stop bit has gone: at the other end now (gd32_sim_send()) */
static void sim_tx_run(void *opaque)
{
    GD32State *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), byte = 10 * usart_bit_ns(s);
    bool any = false;

    if (s->boot || s->us_cut || s->ctl_off || s->board_held) {
        s->sim_txq_len = 0;         /* (reset, without power, the cable out: what was still on its way is lost) */
        return;
    }
    while (s->sim_txq_len && s->sim_tx_end <= now) {
        uint8_t ch = s->sim_txq[s->sim_txq_head];

        s->sim_txq_head = (s->sim_txq_head + 1) % sizeof(s->sim_txq);
        s->sim_txq_len--;
        if (s->us_tx_len < sizeof(s->us_tx)) {
            s->us_tx[s->us_tx_len++] = ch;
        }
        if (s->line_bytes) {
            s->line_bytes(s->board, false, &ch, 1);
        }
        any = true;
        if (s->sim_txq_len) {
            s->sim_tx_end += byte;  /* (the next one started as this one ended) */
        }
    }
    if (s->sim_txq_len) {
        timer_mod(s->sim_tx_timer, s->sim_tx_end);
    }
    if (any) {
        qemu_bh_schedule(s->us_tx_bh);
    }
}

/*
 * What the model says to the printer's computer.  On a paced line (gd32_line_rate()) it goes at the line's rate,
 * as what comes in does: each byte is at the other end when its stop bit has gone, ten bits after it started, and
 * the next starts no sooner.  (Until 2026-12-12 the answer was all there at once: a get_clock's round trip took
 * 0.4-0.8 ms at 230400 baud, where the line alone needs over 1.3.)  Else at once.
 */
void gd32_sim_send(GD32State *s, const uint8_t *buf, int len)
{
    if (s->boot || s->us_cut || s->ctl_off || s->board_held) {     /* (without power, held in reset) */
        return;                     /* the boot loader has the line; or the cable is out */
    }
    if (s->us_paced && s->us_baud) {
        int i;

        if (!s->sim_tx_timer) {
            s->sim_tx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sim_tx_run, s);
        }
        if (!s->sim_txq_len) {
            s->sim_tx_end = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 10 * usart_bit_ns(s);
        }
        for (i = 0; i < len && s->sim_txq_len < sizeof(s->sim_txq); i++) {
            s->sim_txq[(s->sim_txq_head + s->sim_txq_len++) % sizeof(s->sim_txq)] = buf[i];
        }
        s->us_sent += len;
        sim_tx_run(s);
        return;
    }
    if (s->us_tx_len + len <= sizeof(s->us_tx)) {
        memcpy(s->us_tx + s->us_tx_len, buf, len);
        s->us_tx_len += len;
    }
    if (s->line_bytes) {
        s->line_bytes(s->board, false, buf, len);
    }
    s->us_sent += len;
    qemu_bh_schedule(s->us_tx_bh);
}

/* the model drives a pin (level 0 or 1), or makes it an input (level -1; pull: its own resistor up) */
void gd32_sim_pin(GD32State *s, int pin, int level, bool pull)
{
    GD32Port *p;
    int n = pin % 16;

    if (pin < 0 || pin / 16 >= s->nport) {
        return;
    }
    p = &s->port[pin / 16];
    if (p->e230) {
        p->mode = deposit32(p->mode, 2 * n, 2, level >= 0 ? 1 : 0);
        p->omode &= ~(1u << n);
        p->pud = deposit32(p->pud, 2 * n, 2, level < 0 && pull ? 1 : 0);
    } else {
        /* an output, push-pull; or an input: floating (4), or with the chip's pull (8), up by the output latch */
        p->ctl = deposit64(p->ctl, 4 * n, 4, level >= 0 ? 3 : pull ? 8 : 4);
    }
    if (level >= 0 || pull) {
        p->octl = level != 0 ? p->octl | 1u << n : p->octl & ~(1u << n);
    }
    port_changed(s, pin / 16);
    exti_look(s);
}

/*
 * The E230's USART (registers as in the STM32F0).  Its control register 0 is kept in the
 * F303's form - the same bits but for "enabled", which is bit 0 here and bit 13 there.
 */
uint32_t gd32_usart_e230_read(GD32State *s, unsigned reg)
{
    switch (reg) {
    case 0x00: return (s->us_ctl[0] & ~(1 << 13)) | (s->us_ctl[0] >> 13 & 1);
    case 0x04: case 0x08: return s->us_ctl[reg / 4];
    case 0x0c: return s->us_baud;
    case 0x1c:
        if (s->us_stat & US_TC) {
            s->us_tc_seen = true;           /* (the first half of clearing it: usart_poll_send()) */
        }
        return s->us_stat;
    case 0xd0: return s->family == GD32_H737 ? s->us_fcs | US_FCS_TX_FLAGS : 0;
    case 0x24:
        s->us_stat &= ~US_RBNE;
        usart_update(s);
        usart_hold_soon(s);
        return s->us_rx;
    }
    return 0;
}

void gd32_usart_e230_write(GD32State *s, unsigned reg, uint32_t val)
{
    switch (reg) {
    case 0x00: s->us_ctl[0] = (val & ~(1 << 13 | 1)) | (val & 1) << 13; break;
    case 0x04: case 0x08: s->us_ctl[reg / 4] = val; break;
    case 0x0c: s->us_baud = val; break;
    case 0x20: s->us_stat &= ~(val & US_TC); break;
    case 0x28:
        if (usart_polled(s)) {
            usart_poll_send(s, val);
        } else {
            usart_send(s, val);
        }
        break;
    case 0xd0:
        if (s->family == GD32_H737) {
            s->us_fcs = val & ~(US_FCS_TX_FLAGS | 1 << 7);
        }
        break;
    }
    usart_update(s);
}

/*
 * The E230's TIMER2 as Creality's Klipper uses it (src/gd32/gd32e23x_timer.c): a 16-bit
 * counter (prescaler 1; its rate below) that the firmware reads as a free-running clock, with the
 * "reload" register as the moment of the next interrupt.  So it is modelled: the count runs
 * round its 16 bits, and reaching the reload value raises the update flag.  (By the data
 * sheet the count would start again at 0 there; the firmware's arithmetic, and printers
 * that keep time, say it does not.)
 *
 * Its rate, as real printers show it rather than as the data sheet has it.  Creality's firmware
 * (every bed0 build 2023-2026) runs the chip at 72 MHz (HXTAL x 9, AHB and both APBs /1: its
 * USART divisor 313 is 72 MHz / 230400), writes PSC 1 followed by UPG, and says CLOCK_FREQ
 * 72 MHz.  By the GD32E23x manual (timer clock = AHB when the APB prescaler is 1; PSC taken at
 * UPG) that counts at 36 MHz, and so did this model - but a real K1 on Creality's firmware
 * measures its bed chip at 71.83 MHz (klippy's stats: leveling_mcu freq=71831899
 * adj=71834051, steady for minutes).  Kalico's build for the same chip (PSC 0, channel 0's
 * compare as the next interrupt) does count at 72 MHz on a real K1: Kalico warns "configured
 * for 72Mhz but running at ..." at ready beyond 1 %, and a real K1's log has no such warning.
 * The two firmwares' clock set-up and every RCU access are the same instruction for
 * instruction; no register or bit of the manual explains both.  So, as measured: used
 * Creality's way (no channel-0 interrupt: the update interrupt, CAR as the next moment, the
 * count running past CAR - itself not the manual's), the E230's count runs at twice PSC_CLK.
 * (Before 2026-12-04 it ran at 36 MHz here; Creality's probe module, which times the gauges'
 * record by the bed chip's ticks, then saw its readings at half their real spacing.)
 */
static unsigned t2_mul(GD32State *s)
{
    return s->family == GD32_E230 && !(s->t2_inten & 2) ? 2 : 1;
}

static uint64_t t2_ticks(GD32State *s)
{
    return gd32_cycles(s) * t2_mul(s) / (s->t2_psc + 1);
}

static uint16_t t2_count(GD32State *s)
{
    return s->t2_ctl0 & 1 ? s->t2_cnt + (t2_ticks(s) - s->t2_since) : s->t2_cnt;
}

/*
 * Kalico's builds for these chips (SimpleAF's, src/gd32/gd32e23x_timer.c of
 * pellcorp/k1-kalico-firmware - for the F303 too) keep time with TIMER2 the data sheet's way:
 * the count runs round 0xffff and channel 0's compare value (CH0CV, 0x34) is the next
 * interrupt's moment (CH0IF, bit 1 of the flags; CH0IE, bit 1 of DMAINTEN).  Both kinds are
 * done: the moment the count reaches the reload value raises the update flag (bit 0), the
 * moment it reaches CH0CV the channel's (bit 1).  Creality's firmware does not use channel 0.
 */
#define TIMER2_PAGE 0x00400         /* an F303's TIMER2 (not a whole chip's: tim[1] there) */

static void t2_update(GD32State *s)
{
    uint16_t now = t2_count(s);
    uint16_t left = (uint16_t)s->t2_car - now, left_cc = (uint16_t)s->t2_ch0cv - now;
    uint64_t ticks = t2_ticks(s), at;

    qemu_set_irq(s->t2_irq, s->t2_intf & s->t2_inten & 3);
    if (!(s->t2_ctl0 & 1)) {
        timer_del(s->t2_timer);
        return;
    }
    s->t2_up_at = ticks + (left ? left : 0x10000);
    s->t2_cc_at = ticks + (left_cc ? left_cc : 0x10000);
    at = (s->t2_inten & 2 ? MIN(s->t2_up_at, s->t2_cc_at) : s->t2_up_at) * (s->t2_psc + 1);
    timer_mod(s->t2_timer, muldiv64_round_up(at, NANOSECONDS_PER_SECOND, (uint64_t)s->hz * t2_mul(s)));
}

static void t2_expired(void *opaque)
{
    GD32State *s = opaque;
    uint64_t ticks = t2_ticks(s);

    if (ticks >= s->t2_up_at) {
        s->t2_intf |= 1;
    }
    if ((s->t2_inten & 2) && ticks >= s->t2_cc_at) {
        s->t2_intf |= 2;
    }
    t2_update(s);
}

static void t2_sync(GD32State *s)
{
    s->t2_cnt = t2_count(s);
    s->t2_since = t2_ticks(s);
}

static uint32_t t2_read(GD32State *s, unsigned reg)
{
    switch (reg) {
    case 0x00: return s->t2_ctl0;
    case 0x0c: return s->t2_inten;
    case 0x10: return s->t2_intf;
    case 0x24: return t2_count(s);
    case 0x28: return s->t2_psc;
    case 0x2c: return s->t2_car;
    case 0x34: return s->t2_ch0cv;
    }
    return 0;
}

static void t2_write(GD32State *s, unsigned reg, uint32_t val)
{
    t2_sync(s);
    switch (reg) {
    case 0x00: s->t2_ctl0 = val; break;
    case 0x0c: s->t2_inten = val; break;
    case 0x10: s->t2_intf &= val; break;        /* a flag is cleared by writing 0 to it */
    case 0x24: s->t2_cnt = val; break;
    case 0x28: s->t2_psc = val & 0xffff; break;
    case 0x2c: s->t2_car = val & 0xffff; break;
    case 0x34: s->t2_ch0cv = val & 0xffff; break;
    }
    s->t2_since = t2_ticks(s);      /* the count is t2_cnt now, in ticks of the (perhaps new) rate */
    t2_update(s);
}

static void usart_write(GD32State *s, unsigned reg, uint32_t val)
{
    uint8_t ch = val;

    switch (reg) {
    case 0x00:
        s->us_stat &= val | ~(US_RBNE | US_TC);         /* these two are cleared by writing 0 */
        break;
    case 0x04:
        if (usart_polled(s)) {
            usart_poll_send(s, ch);
        } else {
            usart_send(s, ch);
        }
        break;
    case 0x08:
        s->us_baud = val;
        break;
    case 0x0c: case 0x10: case 0x14:
        s->us_ctl[(reg - 0x0c) / 4] = val;
        break;
    case 0x80:
        s->us_ctl3 = s->whole ? val : 0;
        break;
    case 0x84:
        s->us_rt = val;
        break;
    case 0x88:
        s->us_stat1 &= val;                             /* cleared by writing 0 */
        break;
    }
    usart_update(s);
}

/*
 * ---- the rest of an F303, for a chip that runs a whole program of its own (gd32_whole()) ----
 * Creality's Klipper firmware needs none of this; the firmware of their CFS nano filament unit
 * (unit_frame.c and its boards) does, and so does a boot loader in front of it:
 * - a clock that is what the RCU's registers say (8 MHz from the internal oscillator after a
 *   reset, 120 MHz once the firmware has set its PLL up), so that SysTick and the timers count
 *   as the program reckons;
 * - flash that the FMC erases a 2 KiB page of and writes a word into (the program keeps
 *   settings in its last pages; the loader writes a new program);
 * - the chip's own words above the flash: its size and the 12-byte number;
 * - TIMER1 to TIMER6 as counters with an "update" at the end of each period: an interrupt
 *   (the program steps its two motors from TIMER3 and TIMER4, an edge a period), or a request
 *   to DMA0 (TIMER1: the program sends its light chain's bits as compare values, one a period);
 * - DMA0: a channel fed by a timer's updates takes a half-word from memory for each, and at
 *   the end of its count raises "transfer complete" and hands the board the lot;
 * - CAN0: a bxCAN-style controller (bxcan.c) whose bus is the board's - the CAN units' link to
 *   the printer, and the nano's second link (a K3 does not use it).
 * Register layouts: GigaDevice's GD32F30x firmware library, which both programs are built on.
 */

static uint32_t rcu_sys_hz(GD32State *s)
{
    static const uint8_t ahb_shift[8] = { 1, 2, 3, 4, 6, 7, 8, 9 };
    uint32_t cfg0 = s->rcu[0x04 / 4], hz = 8000000;

    if (s->at32) {
        return at32_sys_hz(s);                  /* Artery's PLL is reckoned otherwise (at32.c) */
    }
    if ((cfg0 & 3) == 2) {
        unsigned mf = (cfg0 >> 18 & 15) | (cfg0 >> 27 & 1) << 4 | (cfg0 >> 30 & 1) << 5;
        unsigned factor = mf < 13 ? mf + 2 : mf == 13 ? 15 : mf < 16 ? 16 : mf + 1;

        hz = (cfg0 & (1 << 16) ? 8000000 / ((cfg0 >> 17 & 1) + 1) : 4000000) * factor;
    }
    if (cfg0 & 0x80) {
        hz >>= ahb_shift[cfg0 >> 4 & 7];
    }
    return hz;
}

/* the clock of TIMER1 to TIMER6: APB1's, doubled when APB1 is divided */
static uint32_t tim_clk(GD32State *s)
{
    unsigned div = s->rcu[0x04 / 4] >> 8 & 7;

    return div & 4 ? (s->hz >> (div - 3)) * 2 : s->hz;
}

uint32_t gd32_tim_clk(GD32State *s)
{
    return tim_clk(s);
}

uint32_t gd32_usart_f303_read(GD32State *s, unsigned reg)
{
    return usart_read(s, reg);
}

void gd32_usart_f303_write(GD32State *s, unsigned reg, uint32_t val)
{
    usart_write(s, reg, val);
}

/* a whole chip's clock is now `hz` (an STM32F4's: stm32f4.c reckons it from its RCC) */
void gd32_set_hz(GD32State *s, uint32_t hz)
{
    if (hz && hz != s->hz) {
        s->cyc_base = gd32_cycles(s);
        s->cyc_t0 = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        s->hz = hz;
        systick_arm(s);
    }
}

static void rcu_changed(GD32State *s)
{
    uint32_t hz = rcu_sys_hz(s);
    unsigned div = s->rcu[0x04 / 4] >> 8 & 7;

    s->us_clk = div & 4 ? hz >> (div - 3) : hz;         /* USART1 is on APB1 */
    s->can0.clock_hz = s->us_clk;                       /* and CAN0 */
    if (s->us_on_usart0) {
        div = s->rcu[0x04 / 4] >> 11 & 7;               /* USART0 is on APB2 */
        s->us_clk = div & 4 ? hz >> (div - 3) : hz;
    }

    if (hz != s->hz) {
        s->cyc_base = gd32_cycles(s);
        s->cyc_t0 = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        s->hz = hz;
        systick_arm(s);
    }
}

/* flash and the FMC */

/*
 * The controller itself is gd32_fmc.h.  Two users: the chip's own program (clock 0, the chip's
 * time; its operations are over at once, as they always were here) and the debug port's host
 * (clock 1, the board's time as the port's link carries it: gd32_dbg, below; operations take
 * the data sheet's typical times).
 */
static int fmc_clock(GD32State *s, int64_t *now)
{
    *now = s->dbg_access ? s->dbg_now : qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    return s->dbg_access ? 1 : 0;
}

static void fmc_keep_soon(GD32State *s, hwaddr at, hwaddr len);

static void flash_touched(void *opaque, uint32_t at, uint32_t len)
{
    GD32State *s = opaque;

    memory_region_flush_rom_device(&s->flash, at, len);     /* code translated from there is no longer what is there */
    s->flash_writes++;
    if (s->flash_changed) {
        s->flash_changed(s->board);
    }
    fmc_keep_soon(s, at, len);
}

static uint64_t flash_read(void *opaque, hwaddr addr, unsigned size)
{
    GD32State *s = opaque;

    return ldn_le_p((uint8_t *)memory_region_get_ram_ptr(&s->flash) + addr, size);
}

static void flash_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    GD32State *s = opaque;
    int64_t now;
    int clock = fmc_clock(s, &now);

    s->fmcc.flash = memory_region_get_ram_ptr(&s->flash);
    gd32_fmc_program(&s->fmcc, addr, val, size, clock, now);
}

static const MemoryRegionOps flash_ops = {
    .read = flash_read, .write = flash_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1, .valid.max_access_size = 4,
};

static void fmc_keep_now(GD32State *s, bool whole);

static uint32_t fmc_read(GD32State *s, unsigned reg)
{
    int64_t now;
    int clock = fmc_clock(s, &now);

    if (reg == 0x00) {
        return s->fmc[0];
    }
    return gd32_fmc_read(&s->fmcc, reg, clock, now);
}

static void fmc_write(GD32State *s, unsigned reg, uint32_t val)
{
    int64_t now;
    int clock = fmc_clock(s, &now);
    bool was_locked = s->fmcc.locked;

    if (reg == 0x00) {
        s->fmc[0] = val;
        return;
    }
    s->fmcc.flash = memory_region_get_ram_ptr(&s->flash);
    if (!gd32_fmc_write(&s->fmcc, reg, val, clock, now)) {
        s->dbg_bus_error = true;                /* (a wrong key: the debug port's access ends in a bus error) */
    }
    if (s->fmcc.locked && !was_locked) {
        fmc_keep_now(s, true);                  /* locked again: whoever wrote the flash is done */
    }
}

/*
 * What the flash controller changed, kept in the chip's files - for a chip with Creality's
 * loader, whose program is kept in a file (boot_flash_path: the printer's chip-flash/<chip>.bin,
 * the program's area from 0x08003000) as the loader's own uploads are.  The program's area goes
 * into that file in place, with the `.partial` mark beside it (chip_flash_part()) a moment
 * after the last change; when the controller is locked again or the chip is reset the file is
 * written whole, as long as the program reaches, and the mark goes.  The first 12 KiB - the
 * loader's area, which no file of the printer's holds - go to <file>.loader, written whole; a
 * chip that has that file starts with it.  (A whole chip's board keeps its flash itself:
 * flash_changed.)
 */
static void fmc_keep_now(GD32State *s, bool whole)
{
    uint8_t *flash = memory_region_get_ram_ptr(&s->flash);
    uint32_t size = memory_region_size(&s->flash);
    g_autoptr(GError) err = NULL;

    if (!s->boot_have || !s->boot_flash_path || !s->creality_chip) {
        s->keep_dirty = false;
        return;
    }
    timer_del(s->keep_timer);
    if (s->keep_dirty && s->keep_lo < GD32_APP_OFFSET) {
        g_autofree char *area = g_strconcat(s->boot_flash_path, LOADER_AREA_SUFFIX, NULL);

        if (!g_file_set_contents(area, (const char *)flash, GD32_APP_OFFSET, &err)) {
            warn_report("the chip's first 12 KiB could not be kept in %s: %s", area, err->message);
            g_clear_error(&err);
        }
    }
    if (s->keep_dirty && s->keep_hi > GD32_APP_OFFSET) {
        uint32_t lo = MAX(s->keep_lo, GD32_APP_OFFSET);

        if (!chip_flash_part(s->boot_flash_path, lo - GD32_APP_OFFSET, flash + lo, s->keep_hi - lo, false)) {
            warn_report("the chip's flash could not be kept in %s", s->boot_flash_path);
        }
        s->keep_marked = true;
    }
    s->keep_dirty = false;
    if (whole && s->keep_marked) {
        g_autofree char *mark = g_strconcat(s->boot_flash_path, ".partial", NULL);
        uint32_t end = size;

        /* as long as the program reaches: to the last byte that is not erased (at least the two words a start reads) */
        while (end > GD32_APP_OFFSET + 8 && flash[end - 1] == 0xff) {
            end--;
        }
        end = MIN(size, (end + 3) & ~3u);
        s->boot_extent = end - GD32_APP_OFFSET;
        if (g_file_set_contents(s->boot_flash_path, (const char *)flash + GD32_APP_OFFSET, s->boot_extent, &err)) {
            g_unlink(mark);
            info_report("the chip's program as the flash controller left it (%u bytes) is kept in %s", s->boot_extent, s->boot_flash_path);
        } else {
            warn_report("the chip's flash could not be kept in %s: %s", s->boot_flash_path, err->message);
        }
        s->keep_marked = false;
    }
}

static void fmc_keep_timer(void *opaque)
{
    fmc_keep_now(opaque, false);
}

static void fmc_keep_soon(GD32State *s, hwaddr at, hwaddr len)
{
    if (!s->boot_have || !s->boot_flash_path || !s->creality_chip) {
        return;
    }
    if (!s->keep_dirty) {
        s->keep_lo = at;
        s->keep_hi = at + len;
        s->keep_dirty = true;
    } else {
        s->keep_lo = MIN(s->keep_lo, at);
        s->keep_hi = MAX(s->keep_hi, at + len);
    }
    /* (the host's clock: a halted chip's own time may stand still) */
    timer_mod(s->keep_timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + 200);
}

/* DMA0 */

static void dma_irqs(GD32State *s)
{
    int ch;

    for (ch = 0; ch < 7; ch++) {
        qemu_set_irq(s->dma_irq[ch], (s->dma_intf >> (4 * ch) & s->dma_ch[ch].ctl & 0xe) != 0);
    }
}

/* a request to a channel: one item goes from memory to the peripheral */
static void dma_request(GD32State *s, int ch)
{
    struct GD32Dma *c = &s->dma_ch[ch];
    hwaddr at = c->maddr + 2 * c->done - SRAM_BASE;

    if (!(c->ctl & 1) || !c->cnt) {
        return;
    }
    if (c->maddr >= SRAM_BASE && at + 2 <= SRAM_SIZE && c->done < ARRAY_SIZE(s->dma_buf)) {
        s->dma_buf[c->done] = lduw_le_p((uint8_t *)memory_region_get_ram_ptr(&s->sram) + at);
    }
    c->done++;
    if (--c->cnt == 0) {
        s->dma_intf |= 3 << (4 * ch);           /* something happened; the transfer is complete */
        if (s->dma_frame) {
            s->dma_frame(s->board, ch, s->dma_buf, MIN(c->done, ARRAY_SIZE(s->dma_buf)));
        }
        dma_irqs(s);
    }
}

static uint32_t dma_read(GD32State *s, unsigned reg)
{
    int ch = (reg - 8) / 0x14;

    if (reg == 0) {
        return s->dma_intf;
    }
    if (reg < 8 || ch >= 7) {
        return 0;
    }
    switch ((reg - 8) % 0x14) {
    case 0x00: return s->dma_ch[ch].ctl;
    case 0x04: return s->dma_ch[ch].cnt;
    case 0x08: return s->dma_ch[ch].paddr;
    case 0x0c: return s->dma_ch[ch].maddr;
    }
    return 0;
}

static void dma_write(GD32State *s, unsigned reg, uint32_t val)
{
    int ch = (reg - 8) / 0x14;

    if (reg == 4) {
        int i;

        for (i = 0; i < 7; i++) {               /* a channel's first bit clears its four */
            if (val >> (4 * i) & 1) {
                val |= 0xf << (4 * i);
            }
        }
        s->dma_intf &= ~val;
    } else if (reg >= 8 && ch < 7) {
        struct GD32Dma *c = &s->dma_ch[ch];

        switch ((reg - 8) % 0x14) {
        case 0x00:
            if ((val & 1) && !(c->ctl & 1)) {
                c->done = 0;
            }
            c->ctl = val;
            break;
        case 0x04: c->cnt = val & 0xffff; break;
        case 0x08: c->paddr = val; break;
        case 0x0c: c->maddr = val; break;
        }
    }
    dma_irqs(s);
}

/* TIMER1 to TIMER6 */

#define TIM_CTL0    (0x00 / 4)
#define TIM_DMAINTEN (0x0c / 4)
#define TIM_INTF    (0x10 / 4)
#define TIM_SWEVG   (0x14 / 4)
#define TIM_CNT     (0x24 / 4)
#define TIM_PSC     (0x28 / 4)
#define TIM_CAR     (0x2c / 4)

static int64_t tim_tick_ns(GD32Timer *t, uint64_t ticks)
{
    return muldiv64_round_up(ticks * ((t->reg[TIM_PSC] & 0xffff) + 1), NANOSECONDS_PER_SECOND, tim_clk(t->chip));
}

static int64_t tim_period_ns(GD32Timer *t)
{
    return MAX(tim_tick_ns(t, (t->reg[TIM_CAR] & 0xffff) + 1), 500);
}

/*
 * The end of a period is only an event when something waits for it: the update interrupt, the
 * DMA request (TIMER1's lights), or a single pulse that stops the counter.  A timer that only
 * makes PWM (the units' motors and lights, 40 to 50 kHz) is not woken at every period: that was
 * 150 000 events a second in the CFS mini's emulator, a whole host core.  Its count is reckoned
 * from t0 when read, and a polled update flag when the flags are read (tim_read()).
 */
static bool tim_wanted(GD32Timer *t)
{
    return (t->reg[TIM_DMAINTEN] & 1) || (t->n == 0 && (t->reg[TIM_DMAINTEN] & (1 << 8))) || (t->reg[TIM_CTL0] & (1 << 3));
}

static void tim_update(GD32Timer *t)
{
    qemu_set_irq(t->irq, (t->reg[TIM_INTF] & t->reg[TIM_DMAINTEN] & 0x1f) != 0);    /* the update and the four channels (gd32_capture()) */
    if ((t->reg[TIM_CTL0] & 1) && tim_wanted(t)) {
        timer_mod(t->timer, t->t0 + tim_period_ns(t));
    } else {
        timer_del(t->timer);
    }
}

static void tim_expired(void *opaque)
{
    GD32Timer *t = opaque;

    t->t0 += tim_period_ns(t);
    t->reg[TIM_INTF] |= 1;
    if (t->reg[TIM_CTL0] & (1 << 3)) {
        t->reg[TIM_CTL0] &= ~1;                 /* a single pulse: the counter stops */
    }
    if (t->n == 0 && (t->reg[TIM_DMAINTEN] & (1 << 8))) {
        dma_request(t->chip, 1);                /* TIMER1's update asks DMA0's channel 1 */
    }
    tim_update(t);
}

static uint32_t tim_read(GD32Timer *t, unsigned reg)
{
    if (reg / 4 == TIM_INTF && (t->reg[TIM_CTL0] & 1) && !tim_wanted(t)) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), period = tim_period_ns(t);

        if (now >= t->t0 + period) {
            t->t0 += (now - t->t0) / period * period;   /* periods have ended unwatched: the flag is up */
            t->reg[TIM_INTF] |= 1;
        }
    }
    if (reg / 4 == TIM_CNT && (t->reg[TIM_CTL0] & 1)) {
        int64_t tick = tim_tick_ns(t, 1);

        return ((qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - t->t0) / MAX(tick, 1)) % ((t->reg[TIM_CAR] & 0xffff) + 1);
    }
    return reg < sizeof(t->reg) ? t->reg[reg / 4] : 0;
}

static void tim_write(GD32Timer *t, unsigned reg, uint32_t val)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (reg >= sizeof(t->reg)) {
        return;
    }
    switch (reg / 4) {
    case TIM_CTL0:
        if ((val & 1) && !(t->reg[TIM_CTL0] & 1)) {
            t->t0 = now - tim_tick_ns(t, t->reg[TIM_CNT]);
        }
        t->reg[TIM_CTL0] = val;
        break;
    case TIM_INTF:
        t->reg[TIM_INTF] &= val;                /* a flag is cleared by writing 0 to it */
        break;
    case TIM_SWEVG:
        if (val & 1) {                          /* an update by hand: the count starts anew */
            t->reg[TIM_CNT] = 0;
            t->t0 = now;
        }
        break;
    case TIM_CNT:
        t->reg[TIM_CNT] = val & 0xffff;
        t->t0 = now - tim_tick_ns(t, val & 0xffff);
        break;
    default:
        t->reg[reg / 4] = val;
        break;
    }
    tim_update(t);
}

/*
 * An edge on a pin that is a timer's capture input (a whole chip's; the board made the edge
 * with gd32_set_pin()).  Only what has been needed: PB6 to PB9, channels 1 to 4 of the timer at
 * 0x40000800 (an F103's TIM4, Artery's TMR4, GigaDevice's TIMER3) in the pins' usual places.  A
 * channel that is switched on takes the count and raises its flag - and its interrupt, if
 * asked for; which edges count is not looked at (the U1's mains watch asks for both).
 */
void gd32_capture(GD32State *s, int pin)
{
    GD32Timer *t = &s->tim[2];
    int ch = pin - GD32_PIN('B', 6);

    if (!s->whole || ch < 0 || ch > 3 || !(t->reg[TIM_CTL0] & 1) || !(t->reg[0x20 / 4] >> (4 * ch) & 1)) {
        return;
    }
    t->reg[0x34 / 4 + ch] = tim_read(t, TIM_CNT * 4);
    t->reg[TIM_INTF] |= 2 << ch;
    tim_update(t);
}

void gd32_usart_cut(GD32State *s, bool cut)
{
    s->us_cut = cut;
}

/* the pages of the peripheral area that only such a chip has; false: not one of them */

#define TIMER1      0x00000         /* TIMER1 to TIMER6, a page each */
#define CAN0        0x06400
#define DMA0        0x20000
#define ADC1        0x12800
#define ADC2        0x13c00
#define TIMER0      0x12c00         /* the advanced timer, as TIMER1..6 (PWM; no interrupt wired: no program here wants one) */
#define USART0      0x13800
#define UART3       0x04c00
#define UART4       0x05000

static void adc_write_n(GD32State *s, uint32_t *adc, int n, unsigned reg, uint32_t val);

static bool whole_read(GD32State *s, unsigned page, unsigned reg, uint32_t *v)
{
    switch (page) {
    case TIMER1 ... TIMER1 + 0x400 * 5:
        *v = tim_read(&s->tim[page / 0x400], reg);
        return true;
    case TIMER0:
        *v = tim_read(&s->tim0, reg);
        return true;
    case DMA0:
        *v = dma_read(s, reg);
        return true;
    case ADC1: case ADC2:
        *v = s->adc12[page == ADC2][reg / 4];
        return true;
    case USART0: case UART3: case UART4:
        /* the units' other UARTs (RS-485 fallbacks, nothing on them here): what is written is kept, a byte "sent" at once, nothing comes */
        *v = reg == 0 ? US_TC | US_TBE : reg < 0x100 ? s->uart_stub[page == USART0 ? 0 : page == UART3 ? 1 : 2][reg / 4] : 0;
        return true;
    case CAN0:
        *v = bxcan_read(&s->can0, reg, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        return true;
    }
    return false;
}

static bool whole_write(GD32State *s, unsigned page, unsigned reg, uint32_t val)
{
    switch (page) {
    case TIMER1 ... TIMER1 + 0x400 * 5:
        tim_write(&s->tim[page / 0x400], reg, val);
        return true;
    case TIMER0:
        tim_write(&s->tim0, reg, val);
        return true;
    case DMA0:
        dma_write(s, reg, val);
        return true;
    case ADC1: case ADC2:
        adc_write_n(s, s->adc12[page == ADC2], 1 + (page == ADC2), reg, val);
        return true;
    case USART0: case UART3: case UART4:
        if (reg < 0x100) {
            s->uart_stub[page == USART0 ? 0 : page == UART3 ? 1 : 2][reg / 4] = val;
        }
        return true;
    case CAN0:
        bxcan_write(&s->can0, reg, val, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        return true;
    }
    return false;
}

static void whole_reset(GD32State *s)
{
    int i;

    if (!s->tim[0].timer) {
        return;
    }
    s->cyc_base = gd32_cycles(s);
    s->cyc_t0 = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->hz = s->sim_rx && s->sim_hz ? s->sim_hz : rcu_sys_hz(s);      /* (a simulated chip: its model's, gd32_sim_baud()) */
    s->us_clk = s->hz;
    s->us_ctl3 = s->us_rt = s->us_stat1 = 0;
    s->us_sent = 0;
    s->rxq_len = 0;
    timer_del(s->us_rt_timer);
    gd32_fmc_reset(&s->fmcc);
    for (i = 0; i < 6; i++) {
        memset(s->tim[i].reg, 0, sizeof(s->tim[i].reg));
        tim_update(&s->tim[i]);
    }
    memset(s->tim0.reg, 0, sizeof(s->tim0.reg));
    tim_update(&s->tim0);
    memset(s->dma_ch, 0, sizeof(s->dma_ch));
    memset(s->adc12, 0, sizeof(s->adc12));
    memset(s->uart_stub, 0, sizeof(s->uart_stub));
    s->dma_intf = 0;
    dma_irqs(s);
    s->can0.clock_hz = s->us_clk;
    bxcan_reset(&s->can0);
}

/* CAN0's side of the chip: its bus is the board's, its time the machine's */
static void can_send(void *opaque, const BxCanFrame *f)
{
    GD32State *s = opaque;

    if (s->can_sent) {
        s->can_sent(s->board, f);
    }
}

static void can_irq(void *opaque, int line, bool level)
{
    GD32State *s = opaque;

    qemu_set_irq(s->can_irq[line], level);
}

static void can_wake_at(void *opaque, int64_t ns)
{
    GD32State *s = opaque;

    if (ns < 0) {
        timer_del(s->can_timer);
    } else {
        timer_mod(s->can_timer, ns);
    }
}

static void can_timer_expired(void *opaque)
{
    GD32State *s = opaque;

    bxcan_tick(&s->can0, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

bool gd32_can_receive(GD32State *s, const BxCanFrame *f)
{
    return s->whole && bxcan_receive(&s->can0, f);
}

static void whole_init(GD32State *s, Object *owner, const char *name, DeviceState *armv7m)
{
    static const int tim_irqn[6] = { 28, 29, 30, 50, 54, 55 };
    g_autofree char *n_sys = g_strdup_printf("%s.sysmem", name);
    uint8_t *sys;
    int i;

    for (i = 0; i < 6; i++) {
        s->tim[i].chip = s;
        s->tim[i].n = i;
        s->tim[i].timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, tim_expired, &s->tim[i]);
        s->tim[i].irq = qdev_get_gpio_in(armv7m, tim_irqn[i]);
    }
    s->tim0.chip = s;
    s->tim0.n = 100;                            /* (not TIMER1's DMA request: tim_expired()) */
    s->tim0.timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, tim_expired, &s->tim0);
    for (i = 0; i < 7; i++) {
        s->dma_irq[i] = qdev_get_gpio_in(armv7m, 11 + i);
    }
    for (i = 0; i < 4; i++) {
        s->can_irq[i] = qdev_get_gpio_in(armv7m, 19 + i);      /* CAN0: sent, FIFO 0, FIFO 1, errors and modes */
    }
    s->can0.opaque = s;
    s->can0.send = can_send;
    s->can0.irq = can_irq;
    s->can0.wake_at = can_wake_at;
    s->can_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, can_timer_expired, s);
    /* the chip's own words: how much flash it has (KiB), and its number */
    memory_region_init_rom(&s->sysmem, NULL, n_sys, 0x1000, &error_fatal);
    memory_region_add_subregion(&s->mem, 0x1ffff000, &s->sysmem);
    sys = memory_region_get_ram_ptr(&s->sysmem);
    memset(sys, 0xff, 0x1000);
    stw_le_p(sys + 0x7e0, s->flash_size / KiB);
    stw_le_p(sys + 0x7e2, 48);
    memcpy(sys + 0x7e8, s->uid, 12);
}

/*
 * One of Creality's chips.  Its loader's ID ends in the chip's type, and the type says how much
 * flash it has: G32 a GD32F303xE, 512 KiB; G30 a GD32F303xB, 128 KiB; G21 a GD32E230x8, 64 KiB
 * (the mainboard's was read whole from a real K1 Max: 512 KiB and the size word 0x0200; the
 * other two by their part numbers).  Other types are not known and keep the model's 512 KiB.
 * Such a chip has its flash erased (0xff) where no program is, its size in KiB in the word at
 * 0x1FFF F7E0 [GD32F30x User Manual 1.5.1; the same address on an E230], and - an F303 - the
 * flash controller, for its own program and for the debug port.
 */
void gd32_creality_chip(GD32State *s, const char *loader_id, const uint8_t uid[12])
{
    size_t n = loader_id ? strlen(loader_id) : 0;
    const char *type = n >= 12 ? loader_id + 9 : "";

    s->creality_chip = true;
    s->flash_size = !strncmp(type, "G30", 3) ? 128 * KiB : !strncmp(type, "G21", 3) ? 64 * KiB : 512 * KiB;
    memcpy(s->uid, uid, 12);
}

void gd32_whole(GD32State *s, const uint8_t uid[12], uint32_t flash_size)
{
    s->whole = true;
    s->flash_size = flash_size;
    memcpy(s->uid, uid, 12);
}

uint8_t *gd32_flash(GD32State *s)
{
    return memory_region_get_ram_ptr(&s->flash);
}

/*
 * ---- USART2 ----
 * The K2's tool head board has the extruder's closed-loop motor drive on it: an RS-485 board
 * like those of X and Y, but on this chip's USART2 instead of the printer's own line.
 * Klipper speaks to it through the chip (the firmware's "transparent_send": the bytes go out
 * here, and what comes back within the time given is sent on as "transparent_response").
 * The firmware does not use the USART's interrupt: it looks at the status register from its
 * timer - "may send" (bit 7) and "a byte has come" (bit 5).  So: what is written goes to the
 * boards behind (gd32_behind(); none: nobody answers), and their answer can be read byte by
 * byte, the first a moment after the question's last, the others a byte's time apart.
 * On a board with nothing there, the registers keep what is written and nothing ever comes.
 */
#define U2_TURN_NS  (200 * SCALE_US)

static int64_t u2_byte_ns(GD32State *s)
{
    /* ten bits a byte; the divider is of the 60 MHz of this half of the chip (230400: 260) */
    return s->u2_baud ? (int64_t)s->u2_baud * 10 * NANOSECONDS_PER_SECOND / 60000000 : 43 * SCALE_US;
}

static bool u2_has_byte(GD32State *s)
{
    return s->u2_at < s->u2_len && qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) >= s->u2_due;
}

static uint32_t usart2_read(GD32State *s, unsigned reg)
{
    switch (reg) {
    case 0x00:
        return US_TBE | US_TC | (u2_has_byte(s) ? US_RBNE : 0);
    case 0x04:
        if (u2_has_byte(s)) {
            s->u2_due += u2_byte_ns(s);
            return s->u2_rx[s->u2_at++];
        }
        return 0;
    case 0x08:
        return s->u2_baud;
    case 0x0c: case 0x10: case 0x14:
        return s->u2_ctl[(reg - 0x0c) / 4];
    }
    return 0;
}

static void usart2_write(GD32State *s, unsigned reg, uint32_t val)
{
    switch (reg) {
    case 0x04:
        if (s->u2_line && (s->u2_ctl[0] & (1 << 13 | 1 << 3)) == (1 << 13 | 1 << 3)) {
            int n;

            if (s->u2_at == s->u2_len) {
                s->u2_at = s->u2_len = 0;
            }
            n = t113_rs485_line_byte(s->u2_line, val, s->u2_rx + s->u2_len, sizeof(s->u2_rx) - s->u2_len);
            if (n) {
                if (s->u2_at == s->u2_len) {
                    s->u2_due = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + u2_byte_ns(s) + U2_TURN_NS;
                }
                s->u2_len += n;
            }
        }
        break;
    case 0x08:
        s->u2_baud = val;
        break;
    case 0x0c: case 0x10: case 0x14:
        s->u2_ctl[(reg - 0x0c) / 4] = val;
        break;
    }
}

bool gd32_behind(GD32State *s, const char *description, char **bad)
{
    s->u2_line = t113_rs485_line_new(description, bad);
    return s->u2_line != NULL;
}

int gd32_behind_frame(GD32State *s, const uint8_t *out, int outlen, uint8_t *in, int max)
{
    int n = 0, i;

    for (i = 0; s->u2_line && i < outlen && n < max; i++) {
        n += t113_rs485_line_byte(s->u2_line, out[i], in + n, max - n);
    }
    return n;
}

/* ---- ADC0 ---- */

#define ADC_STAT    (0x00 / 4)
#define ADC_CTL1    (0x08 / 4)
#define ADC_RSQ2    (0x34 / 4)
#define ADC_RDATA   (0x4c / 4)

/* converter `n` (0 to 2: ADC1 and ADC2 only on a whole chip, their channels given to the board as 32 * n + input) */
static void adc_write_n(GD32State *s, uint32_t *adc, int n, unsigned reg, uint32_t val)
{
    if (reg / 4 == ADC_CTL1) {
        if (val & (1 << 22)) {                  /* start a conversion of the first channel in the sequence */
            unsigned ch = adc[ADC_RSQ2] & 0x1f;

            adc[ADC_RDATA] = s->adc_read ? MIN(s->adc_read(s->board, 32 * n + ch), 4095) : 0;
            adc[ADC_STAT] |= 1 << 4 | 1 << 1;   /* started, done */
        }
        val &= ~(1 << 22 | 1 << 3 | 1 << 2);    /* start and both calibration bits clear themselves */
    }
    adc[reg / 4] = val;
}

static void adc_write(GD32State *s, unsigned reg, uint32_t val)
{
    adc_write_n(s, s->adc, 0, reg, val);
}

/* ---- the peripheral area ---- */

static uint64_t periph_read(void *opaque, hwaddr addr, unsigned size)
{
    GD32State *s = opaque;
    unsigned page = addr & ~0x3ff, reg = addr & 0x3fc;
    uint32_t v;

    if (s->at32 && at32_periph_read(s, page, reg, &v)) {
        return v;                               /* what an Artery chip has otherwise, or elsewhere (at32.c) */
    }
    switch (page) {
    case FWDGT:
        return reg < 0x0c ? s->fwdgt[reg / 4] : 0;      /* status: no update pending */
    case USART1:
        return usart_read(s, reg);
    case USART2:
        return usart2_read(s, reg);
    case PMU:
        /* status: the high-drive mode is on and switched to as soon as it is asked for */
        return reg == 0 ? s->pmu[0] : reg == 4 ? (s->pmu[0] & (3 << 16)) : 0;
    case AFIO:
        if (swj_modelled(s) && !(s->rcu[0x18 / 4] & 1)) {
            return 0;                           /* its clock is off (RCU_APB2EN AFEN) */
        }
        return reg >= 0x20 ? 0 : reg == 0x04 ? gd32_pcf0_read(s->afio[1]) : s->afio[reg / 4];
    case EXTI:
        return reg < 0x18 ? s->exti[reg / 4] : 0;
    case GPIOA ... GPIOA + 0x400 * (GD32_NPORT - 1):
        return gpio_read(s, (page - GPIOA) / 0x400, reg);
    case ADC0:
        return reg < 0x100 ? s->adc[reg / 4] : 0;
    case RCU:
        if (reg >= 0x40) {
            return 0;
        }
        v = s->rcu[reg / 4];
        if (reg == 0x00) {                      /* each oscillator and PLL is stable when enabled */
            v = (v & ~0x2a020002) | ((v & 0x15010001) << 1);
        } else if (reg == 0x04) {               /* the system clock is the one chosen */
            v = (v & ~0xc) | ((v & 3) << 2);
        }
        return v;
    case FMC:
        if (s->whole || s->creality_chip) {
            return fmc_read(s, reg);
        }
        return reg < 0x10 ? s->fmc[reg / 4] : 0;
    }
    if (s->stm32 && stm32_periph_read(s, page, reg, &v)) {
        return v;
    }
    if (s->us_on_usart0 && (page == USART0 || page == USART1)) {
        /* the line to the printer is USART0's (us_on_usart0); nothing is on USART1 then */
        return page == USART0 ? usart_read(s, reg) : reg == 0 ? US_TC | US_TBE : 0;
    }
    if (s->whole && whole_read(s, page, reg, &v)) {
        return v;
    }
    if (page == TIMER2_PAGE && s->t2_timer) {
        return t2_read(s, reg);             /* Kalico's clock (t2_update()) */
    }
    qemu_log_mask(LOG_UNIMP, "gd32: read  %08x\n", (unsigned)(PERIPH_BASE + addr));
    return 0;
}

static void periph_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    GD32State *s = opaque;
    unsigned page = addr & ~0x3ff, reg = addr & 0x3fc;

    if (s->at32 && at32_periph_write(s, page, reg, val)) {
        return;
    }
    switch (page) {
    case FWDGT:
        if (reg < 0x0c) {
            s->fwdgt[reg / 4] = val;
        }
        return;
    case USART1:
        usart_write(s, reg, val);
        return;
    case USART2:
        usart2_write(s, reg, val);
        return;
    case PMU:
        if (reg == 0) {
            s->pmu[0] = val;
        }
        return;
    case AFIO:
        if (swj_modelled(s) && !(s->rcu[0x18 / 4] & 1)) {
            return;                             /* its clock is off (RCU_APB2EN AFEN): the write is lost */
        }
        if (reg == 0x04 && swj_modelled(s)) {
            swj_set(s, gd32_pcf0_write(s->afio[1], val), true);
        } else if (reg < 0x20) {
            s->afio[reg / 4] = val;
            exti_look(s);
        }
        return;
    case EXTI:
        if (reg < 0x18) {
            exti_write(s, reg, val);
        }
        return;
    case GPIOA ... GPIOA + 0x400 * (GD32_NPORT - 1):
        gpio_write(s, (page - GPIOA) / 0x400, reg, val);
        return;
    case ADC0:
        if (reg < 0x100) {
            adc_write(s, reg, val);
        }
        return;
    case RCU:
        if (reg < 0x40) {
            s->rcu[reg / 4] = val;
            if (s->whole) {
                rcu_changed(s);
            }
        }
        return;
    case FMC:
        if (s->whole || s->creality_chip) {
            fmc_write(s, reg, val);
        } else if (reg < 0x10) {
            s->fmc[reg / 4] = val;
        }
        return;
    }
    if (s->stm32 && stm32_periph_write(s, page, reg, val)) {
        return;
    }
    if (s->us_on_usart0 && (page == USART0 || page == USART1)) {
        if (page == USART0) {
            usart_write(s, reg, val);
        }
        return;
    }
    if (s->whole && whole_write(s, page, reg, val)) {
        return;
    }
    if (page == TIMER2_PAGE && s->t2_timer) {
        t2_write(s, reg, val);
        return;
    }
    qemu_log_mask(LOG_UNIMP, "gd32: write %08x = %08x\n", (unsigned)(PERIPH_BASE + addr), (unsigned)val);
}

static uint64_t e230_read(void *opaque, hwaddr addr, unsigned size)
{
    GD32State *s = opaque;
    unsigned page = addr & ~0x3ff, reg = addr & 0x3fc;
    uint32_t v;

    switch (page) {
    case 0x00400: return t2_read(s, reg);
    case 0x03000: return reg < 0x0c ? s->fwdgt[reg / 4] : 0;
    case 0x04400: case 0x13800: return gd32_usart_e230_read(s, reg);
    case 0x21000:
        if (reg >= 0x40) {
            return 0;
        }
        v = s->rcu[reg / 4];
        if (reg == 0x00) {                      /* each oscillator and PLL is stable when enabled */
            v = (v & ~0x2a020002) | ((v & 0x15010001) << 1);
        } else if (reg == 0x04) {               /* the system clock is the one chosen */
            v = (v & ~0xc) | ((v & 3) << 2);
        } else if (reg == 0x24) {               /* the watchdog's oscillator too */
            v |= (v & 1) << 1;
        }
        return v;
    case 0x22000: return reg < 0x10 ? s->fmc[reg / 4] : 0;
    }
    qemu_log_mask(LOG_UNIMP, "gd32e230: read  %08x\n", (unsigned)(PERIPH_BASE + addr));
    return 0;
}

static void e230_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    GD32State *s = opaque;
    unsigned page = addr & ~0x3ff, reg = addr & 0x3fc;

    switch (page) {
    case 0x00400: t2_write(s, reg, val); return;
    case 0x03000:
        if (reg < 0x0c) {
            s->fwdgt[reg / 4] = val;
        }
        return;
    case 0x04400: case 0x13800: gd32_usart_e230_write(s, reg, val); return;
    case 0x21000:
        if (reg < 0x40) {
            s->rcu[reg / 4] = val;
        }
        return;
    case 0x22000:
        if (reg < 0x10) {
            s->fmc[reg / 4] = val;
        }
        return;
    }
    qemu_log_mask(LOG_UNIMP, "gd32e230: write %08x = %08x\n", (unsigned)(PERIPH_BASE + addr), (unsigned)val);
}

static const MemoryRegionOps e230_ops = {
    .read = e230_read, .write = e230_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4, .impl.max_access_size = 4,
};

static uint64_t e230_gpio_read(void *opaque, hwaddr addr, unsigned size)
{
    return addr / 0x400 < GD32_NPORT ? gd32_gpio_e230_read(opaque, addr / 0x400, addr & 0x3fc) : 0;
}

static void e230_gpio_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    if (addr / 0x400 < GD32_NPORT) {
        gd32_gpio_e230_write(opaque, addr / 0x400, addr & 0x3fc, val);
    }
}

static const MemoryRegionOps e230_gpio_ops = {
    .read = e230_gpio_read, .write = e230_gpio_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4, .impl.max_access_size = 4,
};

static const MemoryRegionOps periph_ops = {
    .read = periph_read, .write = periph_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4, .impl.max_access_size = 4,
};

/*
 * ---- the chip's power and its reset line ----
 * Whether the processor runs from the next reset: only with power, its reset line let go, and
 * a program of its own (a simulated chip's processor never starts: klipper_sim_board.c.inc).
 */
static void gd32_cpu_gate(GD32State *s)
{
    CPUState *cs = CPU(s->armv7m.cpu);

    if (!s->ctl_cpu_known) {
        s->ctl_cpu_off = cs->start_powered_off;
        s->ctl_cpu_known = true;
    }
    /* (Creality's loader, when the chip has it, runs first and starts the processor: boot_go()) */
    cs->start_powered_off = s->ctl_cpu_off || s->ctl_off || s->board_held || s->boot_have || s->dbg_reset_halt;
}

/*
 * The chip's supply taken away by `who` (CTL_OFF_HAND, CTL_OFF_BOARD), or given back by it; it
 * is without power while either has it off.  Off: a reset that leaves the processor off - every
 * pin let go (heaters off, as at any reset), the line deaf and mute.  On again: the memory is
 * not what it was (cleared here), an N32's backup domain is lost (its boot stage stays),
 * Creality's loader answers first as at the start, and the program starts from nothing - unless
 * the board still holds the reset line low.  The flash is kept.  True: the chip's power changed.
 */
static bool gd32_supply(GD32State *s, unsigned who, bool off)
{
    unsigned was = s->ctl_off;

    s->ctl_off = off ? was | who : was & ~who;
    if (!was == !s->ctl_off) {
        return false;
    }
    if (s->ctl_off && s->dbg) {
        dbg_power_lost(s);
    }
    gd32_cpu_gate(s);
    if (s->ctl_off) {
        s->hq_len = 0;
    } else {
        if (s->sram.ram_block) {
            memset(memory_region_get_ram_ptr(&s->sram), 0, memory_region_size(&s->sram));
        }
        if (s->n32) {
            n32_power_lost(s);
        }
    }
    gd32_reset_why(s, GD32_WHY_POWER, who == CTL_OFF_HAND ? GD32_BY_HOST : GD32_BY_BOARD);
    qemu_system_reset_request(SHUTDOWN_CAUSE_HOST_QMP_SYSTEM_RESET);
    return true;
}

/*
 * The board's reset line (NRST, active low) held low or let go.  Held: the chip is reset and
 * stays so - its processor waits, every pin let go, the line deaf and mute.  Let go: it starts
 * as after any reset, Creality's loader first (it runs at every reset of the real chip).
 * Without power the line changes nothing until the power comes back.
 */
static void gd32_nrst(GD32State *s, bool low)
{
    if (s->board_held == low) {
        return;
    }
    s->board_held = low;
    gd32_cpu_gate(s);
    if (s->ctl_off) {
        return;
    }
    gd32_reset_why(s, GD32_WHY_PIN, GD32_BY_BOARD);
    qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
}

/*
 * The chip looks at the board's lines (../misc/scribbler_chip_lines.h) every LINES_LOOK_NS:
 * the supply the board switches (the K1 family's PB28: all three controller chips) and its
 * reset line (PA07: the mainboard chip's).  A pulse shorter than the look is counted by the
 * board and not missed: the supply off and on, the reset given.  The board's emulator writes
 * them (x2000.c); the chip's emulator starts first and the launcher has removed the last run's
 * file, so all is at rest until the board moves a line.
 */
#define LINES_LOOK_NS   (20 * SCALE_MS)

static void gd32_lines_look(void *opaque)
{
    GD32State *s = opaque;
    ChipLines *l = s->lines;

    timer_mod(s->lines_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + LINES_LOOK_NS);
    if (s->lines_supply) {
        /* the count first: the board writes it after the level */
        uint32_t cycles = qatomic_read(&l->supply_cycles);
        bool off = qatomic_read(&l->supply_off);

        if (off || (s->ctl_off & CTL_OFF_BOARD)) {
            if (gd32_supply(s, CTL_OFF_BOARD, off)) {
                info_report("board lines: the chip's supply is %s", off ? "off" : "on again");
            }
        } else if (cycles != s->lines_cycles) {
            /* off and on again between two looks */
            gd32_supply(s, CTL_OFF_BOARD, true);
            gd32_supply(s, CTL_OFF_BOARD, false);
            info_report("board lines: the chip's supply was off for a moment");
        }
        s->lines_cycles = cycles;
    }
    if (s->lines_nrst) {
        uint32_t pulses = qatomic_read(&l->pulses);
        bool low = qatomic_read(&l->nrst_low);

        if (low != s->board_held) {
            gd32_nrst(s, low);
            info_report("board lines: the chip's reset line is %s", low ? "held low" : "let go");
        } else if (!low && pulses != s->lines_pulses) {
            gd32_nrst(s, true);
            gd32_nrst(s, false);
            info_report("board lines: the chip's reset line was pulsed");
        }
        s->lines_pulses = pulses;
    }
}

static void gd32_lines_init(GD32State *s)
{
    s->lines = cpu_clock_share_file(s->lines_path, sizeof(ChipLines));
    if (!s->lines) {
        warn_report("gd32: cannot share %s: the chip does not see its board's supply switch and reset line", s->lines_path);
        return;
    }
    s->lines_cycles = qatomic_read(&s->lines->supply_cycles);
    s->lines_pulses = qatomic_read(&s->lines->pulses);
    s->lines_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, gd32_lines_look, s);
    timer_mod(s->lines_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + LINES_LOOK_NS);
}

/*
 * ---- a hand at the board ----
 * The machine's property "chip-ctl" (qom-get / qom-set /machine chip-ctl; the launcher's Chips
 * view and `scribbler chips`): what somebody at the printer's board could do to this chip
 * beyond its reset button (which is the monitor's system_reset), and what the chip has seen.
 *
 * Read: "power=on|off|held loader=none|listening|rom|stage resets=N rx=N tx=N baud=N hz=N load=flash|model|flash-file|no" -
 * held: the printer's board holds the reset line low (the Creator 5's mainboard chip, the K1
 * family's); off=hand|board|hand+board with power=off: who took the power away - a hand here,
 * the printer's board switching the chips' supply (the K1 family's PB28), or both;
 * wired=supply|nrst|supply+nrst: the board's lines this chip hangs on (gd32_lines_look());
 * loader: Creality's loader runs, the program not yet (listening), the chip's ROM loader runs,
 * FlashForge's boot stage has the line; resets: so far, the start among them;
 * rx, tx: bytes of the serial line (a line on USB or CAN is not counted); baud: as the program
 * set it, 0 before it has; load: whether load=FILE works (flash: the flash is replaced; model:
 * a simulated chip's model is made anew; flash-file: only from its own flash file, at a reset;
 * no); loadfail=1: a simulated chip was given a program without a Klipper dictionary and goes
 * on as before; dead=lockup pc=0x...: the chip's processor locked up there - its program is
 * broken (half-written, erased, not this chip's) - and stands still until a reset (the board's
 * line, BOOT0 read as always, "boot", load=) or off and on.
 *
 * Written:
 *   off   the chip's supply is taken away: a reset that leaves the processor off - every pin
 *         let go (heaters off, as at any reset), the line deaf and mute;
 *   on    and given back: the memory is not what it was (cleared here), an N32's backup
 *         domain is lost (its boot stage stays), the program starts from nothing;
 *   boot  a reset into the boot loader: BOOT0 held high for this reset (the Creator 5's
 *         mainboard chip: its ROM loader), an N32 with its backup domain's word wiped (the
 *         boot stage stays, "Ready"), Creality's loader answering first as at the start.
 *   load=FILE  another program into the chip's flash, and a reset: the chip held, its flash
 *         replaced by the file's program - read as the program was at the machine's start
 *         (the application behind Creality's loader or FlashForge's boot stage, a whole
 *         image) - and let go.  A chip without a program (simulated): its model reads the
 *         file's dictionary at this reset (sim_flash_look()).
 * A hand's "off" takes this chip alone, nothing else on its supply goes with it.  The board's
 * own switch (wired=supply) takes every chip on it: see gd32_lines_look().
 */
static void gd32_ctl_load_now(CPUState *cpu, run_on_cpu_data data)
{
    GD32State *s = data.host_ptr;
    uint8_t *flash = memory_region_get_ram_ptr(&s->flash);
    uint64_t size = memory_region_size(&s->flash), from;
    g_autofree char *file = g_steal_pointer(&s->ctl_prog);

    if (!file) {
        return;
    }
    switch (s->prog_kind) {
    case 1:
        memset(flash + GD32_APP_OFFSET, 0xff, size - GD32_APP_OFFSET);
        gd32_load_app(s, file);
        break;
    case 2:
        from = s->prog_at >= FLASH_BASE && s->prog_at - FLASH_BASE < size ? s->prog_at - FLASH_BASE : 0;
        memset(flash + from, 0xff, size - from);
        {
            uint32_t app = gd32_load_image(s, file, s->prog_at);

            if (s->n32) {
                n32_new_app(s, app);
            }
        }
        break;
    case 3:
        stm32_load(s, file);
        break;
    }
    tb_flush__exclusive_or_serial();
    info_report("chip-ctl: the chip's flash holds the program of %s now; it starts", file);
    gd32_reset_why(s, GD32_WHY_HOST, GD32_BY_HOST);
    qemu_system_reset_request(SHUTDOWN_CAUSE_HOST_QMP_SYSTEM_RESET);
}

/* the reset ring (gd32_reset_note()): the last entry's cause, and how many entries lie within the last `seconds` of the chip's time */
static const char *const gd32_why_words[] = { "none", "start", "host", "power", "pin", "loader", "program", "watchdog" };
static const char *const gd32_by_words[] = { "none", "host", "board", "chip" };

static const char *gd32_why_word(GD32State *s)
{
    return gd32_why_words[s->reset_notes ? s->reset_ring[(s->reset_notes - 1) % GD32_RESET_RING].why : 0];
}

static unsigned gd32_resets_within(GD32State *s, int seconds)
{
    int64_t from = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - seconds * NANOSECONDS_PER_SECOND;
    uint32_t n = MIN(s->reset_notes, GD32_RESET_RING), i;
    unsigned within = 0;

    for (i = 0; i < n; i++) {
        within += s->reset_ring[(s->reset_notes - 1 - i) % GD32_RESET_RING].at_ns >= from;
    }
    return within;
}

static void gd32_ctl_get(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    GD32State *s = opaque;
    uint32_t div = s->us_baud & 0xffff;
    static const char *const off_by[4] = { "", " off=hand", " off=board", " off=hand+board" };
    g_autofree char *text = g_strdup_printf("power=%s%s loader=%s resets=%u rx=%" PRIu64 " tx=%" PRIu64 " baud=%u hz=%u load=%s%s%s",
        s->ctl_off ? "off" : s->board_held || (s->h7 && gd32h737_held(s)) ? "held" : "on",
        off_by[s->ctl_off & 3],
        s->ctl_off || s->board_held ? "none" : s->h7 && gd32h737_in_rom(s) ? "rom" : s->n32 && n32_line_open(s) ? "stage" :
        s->boot_have && s->boot ? "listening" : "none",
        s->ctl_resets, s->ctl_rx, s->ctl_tx, div && s->us_clk ? (s->us_clk + div / 2) / div : 0, s->hz,
        s->sim_rx ? (s->ctl_sim_load ? "model" : "flash-file") : s->prog_kind ? "flash" : "no",
        s->ctl_load_failed ? " loadfail=1" : "",
        !s->lines ? "" : s->lines_supply && s->lines_nrst ? " wired=supply+nrst" : s->lines_supply ? " wired=supply" : " wired=nrst");
    char *p;
    g_autofree char *more = g_strdup_printf("%s reset_why=%s resets_20s=%u", text, gd32_why_word(s), gd32_resets_within(s, 20));

    g_free(text);
    p = text = g_steal_pointer(&more);
    if (scribbler_lockup_dead) {
        /* the processor locked up (armv7m_nvic.c): a broken program; dead until a reset or its power is cycled - chip-fault has the rest */
        g_autofree char *dead = g_strdup_printf("%s dead=lockup pc=%#x fault=1", text, scribbler_lockup_pc);

        g_free(text);
        p = text = g_steal_pointer(&dead);
    }

    visit_type_str(v, name, &p, errp);
}

/*
 * The machine's property "chip-fault" (qom-get /machine chip-fault, read only): the processor's
 * last lockup (chip_fault.c.inc) and the ring of the last resets, oldest first, each
 *   {"chip_ms":N,"why":"start|host|power|pin|loader|program","by":"host|board|chip","after_lockup":bool}
 * why: the emulator's start; the monitor's system_reset or chip-ctl boot / load=; the chip's
 * supply off or on (chip-ctl off / on, or the board's switch); the board's reset line; a loader
 * on the chip starting a program (Creality's, an STM32's DFU, the H737 ROM loader's Go - which
 * restarts the processor without a reset and is not in resets_total); the chip's own program
 * (SYSRESETREQ: gd32_sysresetreq()).  by: who asked - scribbler or its user, the printer's
 * board, the chip itself.
 */

static void gd32_fault_get(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    GD32State *s = opaque;
    g_autoptr(GString) j = chip_fault_json(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    uint32_t n = MIN(s->reset_notes, GD32_RESET_RING), i;
    char *p;

    g_string_append_printf(j, ",\"resets_total\":%" PRIu32 ",\"resets\":[", s->ctl_resets);
    for (i = 0; i < n; i++) {
        const struct GD32Reset *r = &s->reset_ring[(s->reset_notes - n + i) % GD32_RESET_RING];

        g_string_append_printf(j, "%s{\"chip_ms\":%" PRId64 ",\"why\":\"%s\",\"by\":\"%s\",\"after_lockup\":%s}", i ? "," : "",
                               r->at_ns / SCALE_MS, gd32_why_words[r->why], gd32_by_words[r->by], r->after_lockup ? "true" : "false");
    }
    g_string_append(j, "]}");
    p = j->str;
    visit_type_str(v, name, &p, errp);
}

static void gd32_ctl_set(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    GD32State *s = opaque;
    CPUState *cs = CPU(s->armv7m.cpu);
    g_autofree char *what = NULL;

    if (!visit_type_str(v, name, &what, errp)) {
        return;
    }
    if (!strcmp(what, "off")) {
        if (!gd32_supply(s, CTL_OFF_HAND, true) && (s->ctl_off & CTL_OFF_HAND)) {
            gd32_reset_why(s, GD32_WHY_POWER, GD32_BY_HOST);
            qemu_system_reset_request(SHUTDOWN_CAUSE_HOST_QMP_SYSTEM_RESET);    /* (off again: as before, a reset that leaves it off) */
        }
        info_report("chip-ctl: the chip's power is off%s", s->ctl_off & CTL_OFF_BOARD ? " (the printer's board has its supply off too)" : "");
        return;
    } else if (!strcmp(what, "on")) {
        if (!(s->ctl_off & CTL_OFF_HAND)) {
            error_setg(errp, s->ctl_off ? "chip-ctl: the printer's board has the chip's supply switched off; it is not off by a hand"
                                        : "chip-ctl: the chip has power");
            return;
        }
        gd32_supply(s, CTL_OFF_HAND, false);
        info_report("chip-ctl: %s", s->ctl_off ? "given back by the hand, but the printer's board has the chip's supply switched off: still without power"
                                               : "the chip's power is on again");
        return;
    } else if (!strcmp(what, "boot")) {
        if (s->ctl_off) {
            error_setg(errp, "chip-ctl: the chip is without power");
            return;
        }
        if (s->h7 && gd32h737_boot0_once(s)) {
            info_report("chip-ctl: a reset with BOOT0 high");
        } else if (s->n32 && n32_power_lost(s)) {
            info_report("chip-ctl: a reset into FlashForge's boot stage");
        } else if (s->boot_have) {
            info_report("chip-ctl: a reset: Creality's loader runs first, as at every reset");
        } else {
            error_setg(errp, "chip-ctl: this chip has no boot loader that a reset could start it into");
            return;
        }
    } else if (g_str_has_prefix(what, "load=")) {
        const char *file = what + 5;
        g_autofree char *data = NULL;
        gsize len = 0;

        if (s->ctl_off) {
            error_setg(errp, "chip-ctl: the chip is without power");
            return;
        }
        if (!g_file_get_contents(file, &data, &len, NULL) || len < 8) {
            error_setg(errp, "chip-ctl: no program in %s", file);
            return;
        }
        if (s->sim_rx) {
            if (!s->ctl_sim_load) {
                error_setg(errp, "chip-ctl: this simulated chip takes a program only from its own flash file, at a reset");
                return;
            }
        } else if (!s->prog_kind) {
            error_setg(errp, "chip-ctl: this chip was started without a program file: none can be put in its place");
            return;
        } else if (s->prog_kind == 1 && (g_str_has_suffix(file, ".hex") || len > memory_region_size(&s->flash) - GD32_APP_OFFSET)) {
            error_setg(errp, "chip-ctl: %s is not an application for behind this chip's boot loader", file);
            return;
        } else if (s->prog_kind == 3 && len > s->flash_size) {
            error_setg(errp, "chip-ctl: %s is larger than this chip's flash", file);
            return;
        }
        g_free(s->ctl_prog);
        s->ctl_prog = g_strdup(file);
        if (!s->sim_rx) {
            async_safe_run_on_cpu(cs, gd32_ctl_load_now, RUN_ON_CPU_HOST_PTR(s));
            return;
        }
    } else {
        error_setg(errp, "chip-ctl: off, on, boot or load=FILE (not \"%s\")", what);
        return;
    }
    gd32_reset_why(s, GD32_WHY_HOST, GD32_BY_HOST);
    qemu_system_reset_request(SHUTDOWN_CAUSE_HOST_QMP_SYSTEM_RESET);
}

void gd32_reset_why(GD32State *s, int why, int by)
{
    s->reset_why = why;
    s->reset_by = by;
}

void gd32_reset_note(GD32State *s, int why, int by)
{
    struct GD32Reset *r = &s->reset_ring[s->reset_notes++ % GD32_RESET_RING];

    r->at_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    r->why = why;
    r->by = by;
    r->after_lockup = scribbler_lockup.count != s->reset_lockups;
    s->reset_lockups = scribbler_lockup.count;
}

/*
 * ---- the debug port ----
 * An ARM SW-DP with one memory access port (../misc/scribbler_swd.h), as far as reading and
 * writing the chip's flash needs it (docs/swd.md).  The two wires are pins of the board's
 * computer, in another emulator; that one decodes them and sends whole transactions through a
 * small shared file, which a thread here serves.  The access port's memory is the processor's
 * address space - flash, memory, every peripheral, with their side effects - and the flash
 * controller (gd32_fmc.h), which counts the time for the port's operations on the board's clock.
 *
 * The core's debug registers, of which QEMU's processor has none [ARMv7-M Architecture
 * Reference Manual, C1.6]:
 *   DHCSR 0xE000EDF0  written with the key 0xA05F in its top half: C_DEBUGEN, C_HALT (C_STEP
 *                     and C_MASKINTS are kept and do nothing).  Read: those, S_REGRDY, S_HALT,
 *                     S_RETIRE_ST while it runs, S_RESET_ST (a reset since the last read);
 *   DEMCR 0xE000EDFC  VC_CORERESET: a reset ends halted, before the first instruction;
 *   AIRCR             SYSRESETREQ resets the chip as its own program's request does.
 * Halted, the processor does not run; Creality's loader, which is played here and not run, is
 * halted with it: it takes no bytes and its 16 s stand still.  Let go after a reset, the chip
 * starts as after any reset - the loader first.  The debug registers keep their values across
 * a reset of the chip and lose them with its power; that C_HALT too holds across a reset is
 * read from how debuggers use it (OpenOCD clears it before a "reset run"), the manual leaves
 * its reset to the implementation.  Not modelled: reading and writing the core's registers
 * (DCRSR, DCRDR), single steps, break- and watchpoints, the vector catches other than the
 * reset's.  The identification values: DPIDR 0x2BA01477 (read from a real K1 mainboard's chip
 * by the nocry project), the access port's IDR 0x24770011 and its ROM table's address
 * 0xE00FF003 (ARM's for the Cortex-M3/M4's AHB-AP; not read from this chip).
 */
typedef struct GD32Dbg {
    GD32State *s;
    SwdLink *link;
    SwdDp dp;
    QemuThread thread;
    uint32_t dhcsr, demcr;
    bool reset_seen;                /* S_RESET_ST */
    int reset_pending;              /* the port asked for a reset that has not happened yet */
} GD32Dbg;

#define DBG_DHCSR       0xe000edf0u
#define DBG_DEMCR       0xe000edfcu
#define DBG_AIRCR       0xe000ed0cu
#define DHCSR_C_DEBUGEN (1u << 0)
#define DHCSR_C_HALT    (1u << 1)

/* a word programmed by a debug port's host takes this long, the erases the data sheet's longest times (0: all typical; gd32_fmc.h) */
void gd32_flash_prog_us(GD32State *s, uint32_t us)
{
    s->fmcc.prog_ns = (int64_t)us * 1000;
}

/* a test's fault (the machine's swd-fault-in): this access through the debug port is the one to fail */
static bool dbg_fault_now(GD32State *s)
{
    if (s->dbg_fault_in && !--s->dbg_fault_in) {
        info_report("debug port: a bus error on this access, as asked for (swd-fault-in)");
        return true;
    }
    return false;
}

static void dbg_cpu_halt(CPUState *cs, run_on_cpu_data data)
{
    cs->halted = 1;
    arm_set_cpu_power_state(ARM_CPU(cs), PSCI_OFF);     /* (nothing wakes it: arm_cpu_has_work()) */
}

/* (a core that was halted while asleep in WFI wakes once for nothing, which WFI allows) */
static void dbg_cpu_run(CPUState *cs, run_on_cpu_data data)
{
    arm_set_cpu_power_state(ARM_CPU(cs), PSCI_ON);
    cs->halted = 0;
}

static bool dbg_core_runs(GD32State *s)
{
    return !s->ctl_off && !s->board_held && !(s->boot_have && s->boot) && !s->sim_rx;
}

static void dbg_apply(GD32State *s)
{
    GD32Dbg *d = s->dbg;
    bool en = d->dhcsr & DHCSR_C_DEBUGEN, want = en && (d->dhcsr & DHCSR_C_HALT);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    s->dbg_reset_halt = en && ((d->demcr & 1) || (d->dhcsr & DHCSR_C_HALT));
    gd32_cpu_gate(s);
    if (want && !s->dbg_halted) {
        s->dbg_halted = true;
        s->dbg_at_reset = false;
        s->dbg_boot_left = -1;
        if (s->boot_have && s->boot) {
            /* the loader stands still */
            if (timer_pending(s->boot_wait_timer)) {
                s->dbg_boot_left = MAX(timer_expire_time_ns(s->boot_wait_timer) - now, 0);
            }
            timer_del(s->boot_wait_timer);
            timer_del(s->boot_quiet_timer);
            timer_del(s->boot_go_timer);
        } else if (dbg_core_runs(s)) {
            async_run_on_cpu(CPU(s->armv7m.cpu), dbg_cpu_halt, RUN_ON_CPU_NULL);
        }
        info_report("debug port: the core is halted");
    } else if (!want && s->dbg_halted) {
        bool at_reset = s->dbg_at_reset;

        s->dbg_halted = s->dbg_at_reset = false;
        if (s->ctl_off || s->board_held) {
            /* (nothing runs until the power or the reset line lets it) */
        } else if (at_reset && s->boot_have) {
            boot_start(s, false);
        } else if (s->boot_have && s->boot) {
            if (s->dbg_boot_left >= 0) {
                timer_mod(s->boot_wait_timer, now + s->dbg_boot_left);
            }
        } else if (!s->sim_rx) {
            async_run_on_cpu(CPU(s->armv7m.cpu), dbg_cpu_run, RUN_ON_CPU_NULL);
        }
        s->dbg_boot_left = -1;
        info_report("debug port: the core runs again%s", at_reset ? " (from its reset)" : "");
        if (s->fmcc.n_programs || s->fmcc.n_erases || s->fmcc.while_busy) {
            /* what the port's host did to the flash meanwhile: a programming tool's waits show here */
            info_report("debug port: erased pages: %u; words or half words programmed: %u (%.1f us each; the shortest time from one "
                        "to the next was %.1f us); writes or commands dropped because they came while the flash was busy: %u",
                        s->fmcc.n_erases, s->fmcc.n_programs, (s->fmcc.prog_ns ?: GD32_FMC_PROG_NS) / 1000.0,
                        s->fmcc.least_between / 1000.0, s->fmcc.while_busy);
            s->fmcc.n_programs = s->fmcc.n_erases = s->fmcc.while_busy = 0;
            s->fmcc.last_program = s->fmcc.least_between = 0;
        }
    }
}

/* the chip is reset (gd32_reset()): halted from it, if the debug port asked for that */
static void dbg_at_reset(GD32State *s)
{
    GD32Dbg *d = s->dbg;

    qatomic_set(&d->reset_pending, 0);
    d->reset_seen = true;
    s->dbg_halted = s->dbg_at_reset = s->dbg_reset_halt && !s->ctl_off;
    s->dbg_boot_left = -1;
    if (s->dbg_halted) {
        d->dhcsr |= DHCSR_C_HALT;
        info_report("debug port: the chip was reset and its core is halted before its first instruction");
    }
}

/* the chip's power is gone: so is everything the debug port was told */
static void dbg_power_lost(GD32State *s)
{
    GD32Dbg *d = s->dbg;

    d->dhcsr = d->demcr = 0;
    s->dbg_reset_halt = false;
    s->dbg_halted = s->dbg_at_reset = false;
    swd_dp_power_on(&d->dp);
    qatomic_set(&d->link->power, qatomic_read(&d->link->power) + 1);
    gd32_cpu_gate(s);
}

static bool dbg_mem_read(void *opaque, uint32_t addr, unsigned size, uint32_t *val)
{
    GD32State *s = opaque;
    GD32Dbg *d = s->dbg;
    uint8_t buf[4] = { 0 };
    MemTxResult r;

    if (addr == DBG_DHCSR && size == 4) {
        *val = (d->dhcsr & 0xf) | 1u << 16 | (uint32_t)s->dbg_halted << 17 | (s->dbg_halted ? 0 : 1u << 24) | (uint32_t)d->reset_seen << 25;
        d->reset_seen = false;
        return true;
    }
    if (addr == DBG_DEMCR && size == 4) {
        *val = d->demcr;
        return true;
    }
    if (dbg_fault_now(s)) {
        *val = 0;
        return false;
    }
    s->dbg_bus_error = false;
    s->dbg_access = true;
    r = address_space_read(CPU(s->armv7m.cpu)->as, addr, MEMTXATTRS_UNSPECIFIED, buf, size);
    s->dbg_access = false;
    *val = ldl_le_p(buf);
    return r == MEMTX_OK && !s->dbg_bus_error;
}

static bool dbg_mem_write(void *opaque, uint32_t addr, unsigned size, uint32_t val)
{
    GD32State *s = opaque;
    GD32Dbg *d = s->dbg;
    uint8_t buf[4];
    MemTxResult r;

    if (addr == DBG_DHCSR && size == 4) {
        if (val >> 16 == 0xa05f) {
            d->dhcsr = val & 0xf;
            if (!(d->dhcsr & DHCSR_C_DEBUGEN)) {
                d->dhcsr = 0;                   /* (the other three mean nothing without it) */
            }
            dbg_apply(s);
        }
        return true;
    }
    if (addr == DBG_DEMCR && size == 4) {
        d->demcr = val & 0x010007f1;
        dbg_apply(s);
        return true;
    }
    if (addr == DBG_AIRCR && size == 4 && val >> 16 == 0x05fa && (val & 4)) {
        qatomic_set(&d->reset_pending, 1);      /* (the next transaction waits for it: dbg_thread()) */
    }
    if (dbg_fault_now(s)) {
        return false;
    }
    stl_le_p(buf, val);
    s->dbg_bus_error = false;
    s->dbg_access = true;
    r = address_space_write(CPU(s->armv7m.cpu)->as, addr, MEMTXATTRS_UNSPECIFIED, buf, size);
    s->dbg_access = false;
    return r == MEMTX_OK && !s->dbg_bus_error;
}

static void *dbg_thread(void *opaque)
{
    GD32Dbg *d = opaque;
    GD32State *s = d->s;
    SwdLink *l = d->link;
    int64_t hot_until = 0;

    for (;;) {
        uint32_t asked = qatomic_read(&l->asked);

        if (asked != qatomic_read(&l->done)) {
            uint32_t data = 0, ack;
            int tries;

            /* a reset the port asked for happens in the emulator's main loop: let it, before the next transaction */
            for (tries = 0; qatomic_read(&d->reset_pending) && tries < 400; tries++) {
                g_usleep(500);
            }
            bql_lock();
            s->dbg_now = (int64_t)(qatomic_read(&l->t_lo) | (uint64_t)qatomic_read(&l->t_hi) << 32);
            if (s->ctl_off) {
                ack = SWD_ACK_NONE;             /* no power: nothing drives the line */
            } else if (!swj_sw_dp(s)) {
                ack = SWD_ACK_NONE;             /* SWJ_CFG 100: the two pins are the program's, the port hears nothing */
            } else {
                ack = swd_dp_op(&d->dp, qatomic_read(&l->op), qatomic_read(&l->arg), qatomic_read(&l->extra), &data);
            }
            bql_unlock();
            qatomic_set(&l->data, data);
            qatomic_set(&l->ack, ack);
            qatomic_set(&l->done, asked);
            hot_until = g_get_monotonic_time() + 50000;
        } else if (g_get_monotonic_time() < hot_until) {
            g_thread_yield();                   /* in the middle of a conversation: the answer at once */
        } else {
            g_usleep(2000);
        }
    }
    return NULL;
}

void gd32_debug_port(GD32State *s, const char *link_path)
{
    GD32Dbg *d = g_new0(GD32Dbg, 1);
    SwdTarget t = { .opaque = s, .mem_read = dbg_mem_read, .mem_write = dbg_mem_write };

    d->link = cpu_clock_share_file(link_path, sizeof(SwdLink));
    if (!d->link) {
        warn_report("gd32: cannot share %s: the chip's debug port is not connected to the board", link_path);
        g_free(d);
        return;
    }
    d->s = s;
    swd_dp_init(&d->dp, &t, 0x2ba01477, 0x24770011, 0xe00ff003, 0xfff);
    s->dbg = d;
    qatomic_set(&d->link->done, qatomic_read(&d->link->asked));     /* (nothing of an earlier run is owed) */
    qatomic_set(&d->link->there, qatomic_read(&d->link->there) + 1);
    qemu_thread_create(&d->thread, "swd", dbg_thread, d, QEMU_THREAD_DETACHED);
}

/* the chip's own program asks for a reset (AIRCR.SYSRESETREQ): the reset QEMU's NVIC asks for with nothing on its line, named */
static void gd32_sysresetreq(void *opaque, int n, int level)
{
    GD32State *s = opaque;

    if (level) {
        gd32_reset_why(s, GD32_WHY_PROGRAM, GD32_BY_CHIP);
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
    }
}

void gd32_reset(GD32State *s)
{
    int n;
    int why = s->reset_why ? s->reset_why : s->ctl_resets ? GD32_WHY_HOST : GD32_WHY_START;

    gd32_reset_note(s, why, s->reset_why ? s->reset_by : GD32_BY_HOST);
    s->reset_why = s->reset_by = 0;
    s->ctl_resets++;
    s->st_ctrl = s->st_load = 0;
    s->st_armed = false;
    timer_del(s->st_timer);
    s->dwt_ctrl = 0;
    memset(s->rcu, 0, sizeof(s->rcu));
    s->rcu[0] = 0x83;                           /* the internal 8 MHz oscillator runs */
    memset(s->pmu, 0, sizeof(s->pmu));
    memset(s->fmc, 0, sizeof(s->fmc));
    memset(s->afio, 0, sizeof(s->afio));
    memset(s->exti, 0, sizeof(s->exti));
    s->exti_level = 0;
    if ((s->family == GD32_F303 || s->family == GD32_STM32F4) && s->exti_irq[0]) {
        exti_irqs(s);
    }
    memset(s->fwdgt, 0, sizeof(s->fwdgt));
    memset(s->adc, 0, sizeof(s->adc));
    for (n = 0; n < s->nport; n++) {
        s->port[n].ctl = 0x4444444444444444ull; /* every pin a floating input */
        s->port[n].mode = s->port[n].pud = s->port[n].omode = 0;
        s->port[n].e230 = s->family != GD32_F303 && s->family != GD32_N32G455;
        s->port[n].octl = 0;
        s->port[n].swj_told = 0;
        port_changed(s, n);
    }
    if (s->family == GD32_E230 && s->nport) {
        s->port[0].mode = GD32_E230_GPIOA_CTL; /* PA13, PA14: the debug port's (SWDIO, SWCLK), with their pulls */
        s->port[0].pud = GD32_E230_GPIOA_PUD;
        port_changed(s, 0);
    }
    if (swj_modelled(s)) {
        /* the debug port has its five pins, unless no program of the chip's own runs (swj_modelled()) */
        swj_set(s, s->sim_rx ? GD32_SWJ_OFF << GD32_SWJ_SHIFT : 0, false);
    }
    s->us_stat = US_TC | US_TBE;
    s->us_buf_full = s->us_sh_busy = s->us_tc_seen = false;
    timer_del(s->us_sh_timer);
    memset(s->us_ctl, 0, sizeof(s->us_ctl));
    s->us_baud = 0;                     /* (a chip without a program: its divider below, sim_divider()) */
    s->us_fcs = 0;
    usart_update(s);
    if (s->family == GD32_H737) {
        gd32h737_reset(s);
    }
    if (s->whole) {
        whole_reset(s);
    }
    if (s->stm32) {
        stm32_reset(s);
    }
    if (s->at32) {
        at32_reset(s);
    }
    if (s->n32) {
        n32_reset(s);
    }
    if (s->f4) {
        stm32f4_reset(s);
    }
    sim_divider(s);                     /* (after the clocks a reset gives: whole_reset()) */
    if (s->t2_timer) {
        s->t2_ch0cv = 0;
        s->t2_ctl0 = s->t2_inten = s->t2_intf = s->t2_psc = 0;
        s->t2_car = 0xffff;
        s->t2_cnt = 0;
        t2_update(s);
    }
    if (s->creality_chip || s->whole) {
        fmc_keep_now(s, true);                  /* (what a programmer left unlocked) */
        gd32_fmc_reset(&s->fmcc);
    }
    if (s->dbg) {
        dbg_at_reset(s);
    }
    if (s->boot_have) {
        /* Creality's loader runs from every reset - with the chip's power and its reset line let go, and the core not halted */
        if (s->ctl_off || s->board_held || s->dbg_halted) {
            boot_stop(s);
        } else {
            boot_start(s, why == GD32_WHY_PROGRAM);
        }
    }
}

void gd32_load_app(GD32State *s, const char *file)
{
    g_autofree char *data = NULL;
    gsize len;
    uint8_t *flash = memory_region_get_ram_ptr(&s->flash);

    if (!g_file_get_contents(file, &data, &len, NULL) || len < 8 || len > memory_region_size(&s->flash) - GD32_APP_OFFSET) {
        error_report("gd32: cannot load the firmware %s", file);
        exit(1);
    }
    /*
     * The file is the application only, linked at 0x08003000.  The first 12 KiB of the chip's
     * flash hold Creality's boot loader, which is not in the printer's image; what it does
     * when no update is waiting - take the application's stack pointer and entry and start
     * it - is done by putting those two words where the chip looks for them after reset (a
     * chip with bootloader=on: the loader's model starts it, boot_go()).
     */
    memcpy(flash + GD32_APP_OFFSET, data, len);
    if (!s->creality_chip) {
        memcpy(flash, data, 8);
    }
    /*
     * (One of Creality's chips: the loader's 12 KiB are not ours to make up.  They read erased,
     * unless the debug port has written them and they are kept - gd32_boot_loader_writable() -
     * and what the loader does is played by its model either way.)
     */
    s->prog_kind = 1;
    s->boot_extent = len;
}

uint32_t gd32_load_image(GD32State *s, const char *file, uint32_t raw_at)
{
    g_autofree char *data = NULL;
    gsize len;
    uint8_t *flash = memory_region_get_ram_ptr(&s->flash);
    uint64_t size = memory_region_size(&s->flash);
    uint32_t base = 0, lowest = UINT32_MAX;
    char **lines, **l;

    s->prog_kind = 2;
    s->prog_at = raw_at;
    if (!g_file_get_contents(file, &data, &len, NULL)) {
        error_report("gd32: cannot read the firmware %s", file);
        exit(1);
    }
    if (!g_str_has_suffix(file, ".hex")) {
        if (raw_at < FLASH_BASE || raw_at - FLASH_BASE + len > size) {
            error_report("gd32: the firmware %s does not fit at %08x", file, raw_at);
            exit(1);
        }
        memcpy(flash + raw_at - FLASH_BASE, data, len);
        return raw_at;
    }
    /* records ":LLAAAATT data CC": 00 data, 01 the end, 02 and 04 the upper address bits; 03, 05 (where to start) are not used */
    lines = g_strsplit(data, "\n", -1);
    for (l = lines; *l; l++) {
        g_autofree uint8_t *rec = NULL;
        char *t = g_strstrip(*l);
        size_t n = strlen(t) / 2, i;
        uint8_t sum = 0;
        uint32_t at;

        if (t[0] != ':' || n < 5) {
            continue;
        }
        rec = g_malloc(n);
        for (i = 0; i < n; i++) {
            unsigned v;

            if (sscanf(t + 1 + 2 * i, "%2x", &v) != 1) {
                break;
            }
            rec[i] = v;
            sum += v;
        }
        if (i < n || sum != 0 || rec[0] + 5u != n) {
            error_report("gd32: %s: a bad record: %s", file, t);
            exit(1);
        }
        at = base + (rec[1] << 8 | rec[2]);
        switch (rec[3]) {
        case 0x00:
            if (at < FLASH_BASE || at - FLASH_BASE + rec[0] > size) {
                error_report("gd32: %s: %08x is not in the flash", file, at);
                exit(1);
            }
            memcpy(flash + at - FLASH_BASE, rec + 4, rec[0]);
            lowest = MIN(lowest, at);
            break;
        case 0x02:
        case 0x04:
            if (rec[0] != 2) {
                error_report("gd32: %s: a bad record: %s", file, t);
                exit(1);
            }
            base = (uint32_t)(rec[4] << 8 | rec[5]) << (rec[3] == 0x02 ? 4 : 16);
            break;
        }
    }
    g_strfreev(lines);
    if (lowest == UINT32_MAX) {
        error_report("gd32: %s has no data", file);
        exit(1);
    }
    return lowest;
}

/* the USART's line to the printer's computer: the wire, its queue and its timing */
static void usart_line_init(GD32State *s, Chardev *line)
{
    qemu_chr_fe_init(&s->chr, line, &error_abort);
    s->us_tx_bh = qemu_bh_new(usart_tx_bh, s);
    s->us_sh_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, usart_shift, s);
    s->us_rx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, usart_rx_timer, s);
    s->hq_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, usart_hold_timer, s);
    s->hq_off = g_strcmp0(scribbler_getenv("LINE_HOLD"), "0") == 0;
    s->us_rt_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, usart_rt_expired, s);
    qemu_chr_fe_set_handlers(&s->chr, usart_can_receive, usart_receive, NULL, NULL, s, NULL, true);
}

void gd32_sim_line(GD32State *s, Chardev *line, uint32_t clk)
{
    s->us_clk = clk;
    usart_line_init(s, line);
}

void gd32_init(GD32State *s, Object *owner, const char *name, GD32Family family, Chardev *usart1)
{
    bool e230 = family == GD32_E230, h737 = family == GD32_H737;
    bool n32 = family == GD32_N32G455 || family == GD32_N32G430;
    bool f4 = family == GD32_STM32F4;       /* (s->f4 made by stm32f4_chip()) */
    g_autofree char *n_mem = g_strdup_printf("%s.mem", name), *n_flash = g_strdup_printf("%s.flash", name);
    g_autofree char *n_alias = g_strdup_printf("%s.flash.alias", name), *n_sram = g_strdup_printf("%s.sram", name);
    g_autofree char *n_periph = g_strdup_printf("%s.periph", name), *n_clk = g_strdup_printf("%s.sysclk", name);
    g_autofree char *n_st = g_strdup_printf("%s.systick", name), *n_dwt = g_strdup_printf("%s.dwt", name);
    g_autofree char *n_gpio = g_strdup_printf("%s.gpio", name);
    DeviceState *armv7m;
    /* a whole chip with more flash than an F303's 512 KiB, or more memory than its 64 KiB (an AT32F403A: at32.c) */
    uint64_t flash_size = s->whole ? MAX(FLASH_SIZE, s->flash_size) : s->creality_chip ? s->flash_size : FLASH_SIZE;
    uint64_t sram_size = s->sram_size ?: SRAM_SIZE;

    s->family = family;
    s->hz = h737 ? GD32H737_HZ : e230 ? 72000000 : family == GD32_N32G455 ? N32G455_HZ : family == GD32_N32G430 ? N32G430_HZ :
            f4 ? 16000000 : GD32_HZ;
    s->nport = h737 ? GD32_PORTS : family == GD32_N32G430 ? 4 : f4 ? 8 : GD32_NPORT;
    /* the USART's clock: an H737's 150 MHz, an N32's USART1 on half the processor's */
    s->us_clk = h737 ? GD32H737_HZ / 4 : e230 ? 72000000 : n32 ? s->hz / 2 : f4 ? 16000000 : 60000000;
    s->sysclk = clock_new(owner, n_clk);
    clock_set_hz(s->sysclk, s->hz);

    memory_region_init(&s->mem, owner, n_mem, UINT64_MAX);
    if (h737) {
        gd32h737_map(s, owner, name);
    } else if (n32) {
        n32_map(s, owner, name);
    } else if (f4) {
        stm32f4_map(s, owner, name);
    } else {
        if (s->whole || (s->creality_chip && !e230)) {
            /* flash that the firmware can erase and write through the FMC: reads are the memory's, writes come to flash_write() */
            memory_region_init_rom_device(&s->flash, NULL, &flash_ops, s, n_flash, flash_size, &error_fatal);
        } else {
            memory_region_init_rom(&s->flash, NULL, n_flash, flash_size, &error_fatal);
        }
        if (s->creality_chip) {
            g_autofree char *n_sys = g_strdup_printf("%s.sysmem", name);
            uint8_t *sys;

            memset(memory_region_get_ram_ptr(&s->flash), 0xff, flash_size);
            /* the chip's own words: its flash in KiB, and (an F303) its number; the word for its memory's size is not set (not known for each type) */
            memory_region_init_rom(&s->sysmem, NULL, n_sys, 0x1000, &error_fatal);
            memory_region_add_subregion(&s->mem, 0x1ffff000, &s->sysmem);
            sys = memory_region_get_ram_ptr(&s->sysmem);
            memset(sys, 0xff, 0x1000);
            stw_le_p(sys + 0x7e0, flash_size / KiB);
            if (!e230) {
                memcpy(sys + 0x7e8, s->uid, 12);
            }
        }
        s->fmcc.size = flash_size;
        s->fmcc.page = 0x800;
        s->fmcc.opaque = s;
        s->fmcc.touched = flash_touched;
        s->fmcc.zero_ok = !s->stm32 && !s->at32;
        s->fmcc.timed[1] = true;                /* (the debug port's host: gd32_fmc.h) */
        s->fmcc.locked = true;
        s->keep_timer = timer_new_ms(QEMU_CLOCK_REALTIME, fmc_keep_timer, s);
        s->dbg_boot_left = -1;
        memory_region_init_alias(&s->flash_alias, owner, n_alias, &s->flash, 0, flash_size);
        memory_region_add_subregion(&s->mem, FLASH_BASE, &s->flash);
        memory_region_add_subregion(&s->mem, 0, &s->flash_alias);
        memory_region_init_ram(&s->sram, NULL, n_sram, sram_size, &error_fatal);
        memory_region_add_subregion(&s->mem, SRAM_BASE, &s->sram);
        memory_region_init_io(&s->io_periph, owner, e230 ? &e230_ops : &periph_ops, s, n_periph, PERIPH_SIZE);
        memory_region_add_subregion(&s->mem, PERIPH_BASE, &s->io_periph);
    }
    if (e230) {
        memory_region_init_io(&s->io_gpio, owner, &e230_gpio_ops, s, n_gpio, 0x400 * GD32_NPORT);
        memory_region_add_subregion(&s->mem, 0x48000000, &s->io_gpio);
        /*
         * The K1 family's bed chip: while it samples its four strain gauges, Creality's
         * firmware (bed0_110_G21) does nothing else - it polls each gauge's data line between
         * SysTick waits of 1 and 2 us, a register read every few instructions.  QEMU's way
         * with such reads (gd32h737.c, tcg_io_in_place) cost the emulator four to eight times
         * the chip's time there, and the printer's time was slowed 10 to 20 times while it
         * probed.  SCRIBBLER_IO_IN_PLACE=0 for QEMU's way.
         */
        tcg_io_in_place = g_strcmp0(scribbler_getenv("IO_IN_PLACE"), "0") != 0;
        /* and its waits on SysTick between them skipped (systick_read()); SCRIBBLER_SYSTICK_SKIP=0: waited out */
        s->st_skip = g_strcmp0(scribbler_getenv("SYSTICK_SKIP"), "0") != 0;
    }

    /* a chip whose program is broken is a dead chip in the printer, not the end of its emulator (armv7m_nvic.c) */
    scribbler_lockup_stops = true;
    object_initialize_child(owner, name, &s->armv7m, TYPE_ARMV7M);
    armv7m = DEVICE(&s->armv7m);
    qdev_prop_set_uint32(armv7m, "num-irq", h737 ? GD32H737_NIRQ : s->at32 ? 96 : n32 ? N32_NIRQ : f4 ? 97 : 68);
    qdev_prop_set_uint8(armv7m, "num-prio-bits", 4);
    qdev_prop_set_string(armv7m, "cpu-type", h737 ? ARM_CPU_TYPE_NAME("cortex-m7") : ARM_CPU_TYPE_NAME("cortex-m4"));
    qdev_prop_set_bit(armv7m, "enable-bitband", !h737);     /* a Cortex-M7 has no bit-band areas */
    if (h737) {
        /* this chip does not start at address 0, where its fast RAM is, but in its flash (its option bytes say where) */
        qdev_prop_set_uint32(armv7m, "init-svtor", FLASH_BASE);
        qdev_prop_set_uint32(armv7m, "init-nsvtor", FLASH_BASE);
        /* its memory protection unit is gd32h737.c's: registers that are kept, nothing enforced - see there */
        qdev_prop_set_uint32(armv7m, "mpu-ns-regions", 0);
    }
    qdev_connect_clock_in(armv7m, "cpuclk", s->sysclk);
    object_property_set_link(OBJECT(armv7m), "memory", OBJECT(&s->mem), &error_abort);
    sysbus_realize(SYS_BUS_DEVICE(armv7m), &error_fatal);
    /* the program's own reset request: the same reset, its cause kept (gd32_sysresetreq()) */
    qdev_connect_gpio_out_named(armv7m, "SYSRESETREQ", 0, qemu_allocate_irq(gd32_sysresetreq, s, 0));

    /* our SysTick over QEMU's, and the cycle counter where QEMU has nothing */
    s->st_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, systick_expired, s);
    s->st_irq = qdev_get_gpio_in_named(DEVICE(&s->armv7m.nvic), "systick-trigger", 0);
    memory_region_init_io(&s->io_systick, owner, &systick_ops, s, n_st, 0x10);
    memory_region_add_subregion_overlap(&s->armv7m.container, 0xe000e010, &s->io_systick, 10);
    memory_region_init_io(&s->io_dwt, owner, &dwt_ops, s, n_dwt, 0x1000);
    memory_region_add_subregion_overlap(&s->armv7m.container, 0xe0001000, &s->io_dwt, 10);

    /* the E230's firmware uses USART0, the H737's USART2 (the Creator 5's: USART0), an N32's USART1 */
    s->us_irq = qdev_get_gpio_in(armv7m, e230 ? 27 : h737 ? (s->h7_creator5 ? GD32H737_USART0_IRQ : GD32H737_USART2_IRQ) :
                                 family == GD32_N32G455 ? N32G455_USART1_IRQ : family == GD32_N32G430 ? N32G430_USART1_IRQ :
                                 s->us_irqn ?: USART1_IRQ);
    if (h737) {
        gd32h737_connect(s);
    }
    if (n32) {
        n32_connect(s);
    }
    if (family == GD32_F303 || f4) {
        static const int exti_irqn[7] = { 6, 7, 8, 9, 10, 23, 40 };     /* (an STM32F4's are the same) */
        int i;

        for (i = 0; i < 7; i++) {
            s->exti_irq[i] = qdev_get_gpio_in(armv7m, exti_irqn[i]);
        }
    }
    if (s->whole && !f4) {
        whole_init(s, owner, name, armv7m);
    }
    if (f4) {
        stm32f4_connect(s, owner, name, armv7m);
    }
    if (s->stm32) {
        stm32_connect(s, armv7m);
    }
    if (s->at32) {
        at32_connect(s, owner, name, armv7m);
    }
    if (e230) {
        s->t2_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, t2_expired, s);
        s->t2_irq = qdev_get_gpio_in(armv7m, 16);
    } else if (!h737 && !n32 && !s->whole && !s->stm32) {
        /* an F303's TIMER2, for Kalico's clock (its interrupt is 29); APB1's timer clock is the CPU's at 120 MHz */
        s->t2_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, t2_expired, s);
        s->t2_irq = qdev_get_gpio_in(armv7m, 29);
    }
    if (!s->whole) {
        /*
         * Kalico sleeps between its timers (Creality's firmware never does): without this a
         * sleeping chip's time falls behind the host's by ~8 % (each wake-up's cost), its lag
         * shows, and the printer is slowed for it (lag_tick()).  See stm32f103().
         *   The GD32H737 too (until 2026-12-06 not: Creality's K3 firmware never sleeps, and the
         * simulated H737 had it on its own, klipper_sim_c5_board.c.inc).  A Creator 5's erased
         * chip locks up at its first start (armv7m_nvic.c, nvic_lockup()) or waits in its ROM
         * loader with its processor stopped, and Kalico sleeps once flashed: each wake-up of the
         * emulator for its timers lost the chip that much time for good.  It fell 3-11 ms behind
         * (on Windows and macOS 30-60) and held the whole printer at 1/20 through OCFS's first
         * start; with no slowing allowed (lag_slow=1), a second behind and more.
         */
        icount_idle_catch_up = !scribbler_getenv("IDLE_CATCHUP") || atoi(scribbler_getenv("IDLE_CATCHUP")) != 0;
    }
    usart_line_init(s, usart1);
    if (s->lines_path && (s->lines_supply || s->lines_nrst)) {
        gd32_lines_init(s);                 /* the board's supply switch and reset line (the K1 family's) */
    }
    if (!object_property_find(owner, "chip-ctl")) {
        object_property_add(owner, "chip-ctl", "str", gd32_ctl_get, gd32_ctl_set, NULL, s);
        object_property_set_description(owner, "chip-ctl", "What the chip has seen (power, loader, resets, bytes, baud); "
                                        "written: off, on (its power), boot (a reset into its boot loader)");
    }
    if (!object_property_find(owner, "chip-fault")) {
        object_property_add(owner, "chip-fault", "str", gd32_fault_get, NULL, NULL, s);
        object_property_set_description(owner, "chip-fault", "The processor's last lockup and the last resets with their causes (JSON)");
    }
}
