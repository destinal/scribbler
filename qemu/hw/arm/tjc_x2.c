/*
 * TJC X2-series serial touch panel (the QIDI Plus 4's screen, TJC8048X250_011): the panel's own processor running
 * the panel firmware that travels inside the screen program (.tft file), with the program in the panel's flash.
 *
 * Written from our own notes on which registers the panel firmware touches and how (tjc job, register map in its
 * NOTES). Nothing of TJC's is in this file. The machine is started with the screen program file: tft=FILE.
 *
 * Memory map (as the firmware uses it):
 *   0x00000000  8 MiB SDRAM; the firmware runs here (its stack tops out at 0x00800000)
 *   0xc0000000  the same SDRAM as the 2D engine sees it
 *   0x10000000  window onto the serial flash (read command set at 0x40001008; in 4-byte mode the address's top byte
 *               also goes to 0x40001014, and the firmware uses the window at 0x10000000 + the full address)
 *   0x20000000  512 KiB SRAM
 *   0x40000000  system control (clocks, PLL, pin functions)       0x40001000  serial flash controller
 *   0x40006000  UART (host line, IRQ 20)                           0x40007000  timers (0x124: microseconds; ch 3: IRQ 54)
 *   0x40003000  SPI master (0x60 data, 0x64 status)                 0x40008000  watchdog
 *   0x4000a000  CRC unit
 *   0x40019000  display pins (0x08 = 2 hands them to a second flash chip select)
 *   0x40020000  DMA controller (IRQ 4)                             0x40024000  2D engine
 *   0x40026000  LCD controller (IRQ 48: once a frame)              0x40042000  second UART (IRQ 62)
 *   0xe0042000  cache controller
 * The display (tjc_x2_display.c.inc) is a QEMU graphic console, 800 x 480 as the firmware sets the controller up;
 * touch (tjc_x2_touch.c.inc) comes from QEMU's absolute pointer: a capacitive controller on the bit-banged I2C bus
 * (touch=gt or touch=ft) or, for model=TJC8048X250_011R, the resistive screen's converter at 0x4000c000.
 * The serial flash (32 MiB here) holds, as on a panel whose program was downloaded: the factory records at 0x110000
 * (ours, synthetic; the panel is registered, as a printer's panel comes from the factory), the settings block at
 * 0x120000/0x130000 (with the touch calibration) and the screen program at 0x160000.
 * flash=FILE keeps it between runs (made from tft=FILE the first time); a program downloaded into the panel stays.
 * The factory records are always written anew from the options (model=, touch=).
 * The panel's boot code (in the chip, not in the .tft) is stood in for: the firmware is taken from the screen program
 * in flash, its words un-XORed with its length (all but the header block at 0x1c8, which is stored as is), and put at
 * address 0, which is what the boot code leaves behind.
 *
 * sim=on (or SCRIBBLER_TJC_SIM=1): a simulated panel instead, with no processor (tjc_x2_sim.c.inc): our own code reads
 * the screen program in the same flash and runs it. Flash, factory records, line, display and touch are shared.
 */
#include "qemu/osdep.h"
#include <math.h>
#include "qemu/units.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/irq.h"
#include "hw/core/loader.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/qdev-properties.h"
#include "hw/arm/armv7m.h"
#include "hw/arm/boot.h"
#include "exec/cputlb.h"
#include "hw/arm/machines-qom.h"
#include "hw/misc/unimp.h"
#include "chardev/char-fe.h"
#include "system/address-spaces.h"
#include "system/system.h"
#include "system/runstate.h"
#include "system/reset.h"
#include "target/arm/cpu.h"
#include "ui/console.h"
#include "ui/input.h"

#define TYPE_TJC_X2_MACHINE MACHINE_TYPE_NAME("tjc-x2")
OBJECT_DECLARE_SIMPLE_TYPE(TjcX2, TJC_X2_MACHINE)

#define TJC_NIRQ        64               /* the firmware's vector table has 112, but none above 62 is used */
#define TJC_CPU_HZ      200000000
#define TJC_IO_BASE     0x40000000
#define TJC_IO_SIZE     0x50000
#define TJC_SDRAM_SIZE  (8 * MiB)
#define TJC_XIP_BASE    0x10000000
#define TJC_XIP_SIZE    (256 * MiB)
#define TJC_FLASH_RECORDS 0x110000       /* the factory records */
#define TJC_FLASH_SETTINGS 0x120000      /* the settings block (and its second home at 0x130000) */
#define TJC_FLASH_PROGRAM 0x160000       /* where the panel keeps the screen program */
#define TJC_RES_TABLE   0x20000          /* the .tft's resource table: 12 x {addr, len, type...}, addr from here */
#define TJC_ADC_X(x)    ((x) * 4 + 400)  /* the resistive screen's converter readings, matched by the calibration */
#define TJC_ADC_Y(y)    ((y) * 5 + 400)  /* in the settings block */
#define TJC_DEFAULT_MODEL "TJC8048X250_011C"   /* 15-16 characters ending in R, N or C: the firmware checks that */
#define TJC_FW_HDR      0x1c8            /* the firmware image's header block (check word, build, length, tag): */
#define TJC_FW_HDR_LEN  0xa0             /* stored unscrambled; the firmware compares it with the copy in flash */

#define R_SYS_CLKSEL    0x090
#define R_SYS_PLLSTAT   0x1a4
#define R_SYS_PINFLASH  0x2dc            /* bit 2: the first flash chip selected */
#define FL_BASE         0x1000
#define TIM_BASE        0x7000
#define SPI_BASE        0x3000           /* SPI master: the SD card slot (no card here) */
#define TIM_US          0x7124           /* free-running microsecond counter */

typedef struct TjcUart {
    struct TjcX2 *m;
    uint32_t base;
    qemu_irq irq;
    CharFrontend chr;
    uint8_t fifo[256];
    unsigned head, count;
    /* the line: bytes taken from the other end in chunks, each with the time it arrives at the line's rate (one per
     * character time); they enter the FIFO at that time, seen as soon as the firmware looks (status or data read) */
    uint8_t lq[1024];
    int64_t lq_at[1024];
    unsigned lq_head, lq_count;
    int64_t line_free;                  /* when the line is next free: the last byte's arrival */
    int64_t rx_signalled;               /* the last time the timer brought bytes in */
    QEMUTimer *rx_timer;
} TjcUart;

typedef struct TjcTimer {
    QEMUTimer *t;
    qemu_irq irq;
    int ch;
} TjcTimer;

struct TjcX2 {
    MachineState parent;
    ARMv7MState armv7m;
    Clock *sysclk;
    MemoryRegion sdram, sdram_alias, sram, io, xip, cache;
    char *tft, *model, *touch, *flash_file;
    bool flash_dirty;
    QEMUTimer *flash_timer;
    Notifier flash_exit;
    uint8_t *flash;
    uint32_t flash_size;
    uint32_t fl_cmd, fl_idx, fl_addr;
    uint32_t crc;
    uint8_t fl_sr[3];
    bool fl_4byte;
    uint8_t fl_seen[1024];
    uint32_t regs[TJC_IO_SIZE / 4];
    uint8_t seen[TJC_IO_SIZE / 4];       /* bit 0: read logged, bit 1: write logged */
    uint32_t cache_regs[0x200 / 4];
    uint32_t d2_clut[2][256];
    uint32_t d2_isr;
    bool spi_rx;
    bool poll_streak;                   /* idle: the firmware only spinning since poll_t0 */
    int64_t rx_last;                    /* the last byte on a line */
    MemoryRegion nvic_watch;
    int64_t poll_t0;
    QEMUTimer *idle_timer;
    QEMUTimer *wdog_timer;
    qemu_irq lcd_irq;
    QEMUTimer *lcd_timer;
    QemuConsole *con;
    uint32_t *lcd_buf;
    unsigned lcd_w, lcd_h;
    int touch_kind;
    unsigned tx, ty;                    /* the touch, in screen pixels */
    int ax, ay;                         /* QEMU's pointer, 0..INPUT_EVENT_ABS_MAX */
    bool bdown, touch_down, touch_ready;
    QEMUTimer *touch_timer;
    uint32_t port_out[8];
    uint8_t i2c_state, i2c_nbit, i2c_sh, i2c_out, i2c_widx;
    bool i2c_sda, i2c_ackclk, i2c_nack, i2c_rw;
    uint16_t i2c_ptr;
    TjcUart uart[2];
    TjcTimer tim[8];
    bool sim_on;                        /* sim=on: no processor, the program run by tjc_x2_sim.c.inc */
    struct TjcSim *sim;
};

static void sim_line_in(TjcX2 *s);
static uint32_t sim_line_baud(TjcX2 *s);
static void sim_touch(TjcX2 *s, unsigned x, unsigned y, bool down);

static uint64_t now_us(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1000;
}

static void note(TjcX2 *s, hwaddr off, bool write, uint64_t v)
{
    uint8_t bit = write ? 2 : 1;

    if (!(s->seen[off / 4] & bit)) {
        s->seen[off / 4] |= bit;
        qemu_log_mask(LOG_UNIMP, "tjc: first %s 0x%08x %s 0x%" PRIx64 " (pc 0x%x)\n", write ? "write" : "read",
                      (unsigned)(TJC_IO_BASE + off), write ? "<-" : "->", v,
                      (unsigned)ARM_CPU(first_cpu)->env.regs[15]);
    }
}

/* ---- UART: 0x00 data, 0x04 baud, 0x0c control, 0x10 format, 0x14 status, 0x18 FIFO levels, 0x1c irq enable, 0x20 clear */

static void uart_update(TjcUart *u)
{
    uint32_t ie = u->m->regs[(u->base + 0x1c) / 4];

    qemu_set_irq(u->irq, (ie & 0x20) && u->count);
}

/* one character's time on the line (start, 8 data, stop bits) at the rate the firmware set: 48 MHz / (oversampling *
 * divider), register 0x04 bits 19:16 = oversampling - 1, bits 15:0 = divider */
static int64_t uart_char_ns(TjcUart *u)
{
    uint32_t v = u->m->regs[(u->base + 0x04) / 4], div = v & 0xffff, osr = ((v >> 16) & 0xf) + 1;
    uint64_t baud = u->m->sim ? sim_line_baud(u->m) : div ? 48000000 / (osr * div) : 115200;

    return 10 * NANOSECONDS_PER_SECOND / MAX(baud, 300);
}

/* At most this often the interrupt for newly arrived bytes is raised (a byte waits for it up to this long, as an
 * interrupt on the real panel may: the firmware masks its UART interrupt in its critical sections); the firmware that
 * reads the status sees each byte at its own time. One event per byte made QEMU's main loop the panel's main cost. */
#define UART_RX_EVENT_NS (250 * SCALE_US)

/* bytes whose time has come go into the FIFO; the timer is set for the next one */
static void uart_line_in(TjcUart *u, bool from_timer)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    bool took = false;

    if (u->m->sim) {                            /* the simulated panel takes the bytes itself */
        sim_line_in(u->m);
        return;
    }
    while (u->lq_count && u->lq_at[u->lq_head] <= now && u->count < sizeof(u->fifo)) {
        u->fifo[(u->head + u->count++) % sizeof(u->fifo)] = u->lq[u->lq_head];
        u->lq_head = (u->lq_head + 1) % sizeof(u->lq);
        u->lq_count--;
        took = true;
    }
    if (took) {
        u->m->rx_last = now;
        if (u->lq_count < sizeof(u->lq) / 2) {
            qemu_chr_fe_accept_input(&u->chr);
        }
    }
    if (from_timer) {
        u->rx_signalled = now;
    }
    if (u->lq_count) {
        timer_mod(u->rx_timer, MAX(u->lq_at[u->lq_head], u->rx_signalled + UART_RX_EVENT_NS));
    }
}

static int uart_can_receive(void *opaque)
{
    TjcUart *u = opaque;

    return sizeof(u->lq) - u->lq_count;
}

static void uart_rx_due(void *opaque)
{
    TjcUart *u = opaque;

    uart_line_in(u, true);
    uart_update(u);
}

static void uart_receive(void *opaque, const uint8_t *buf, int size)
{
    TjcUart *u = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), ch = uart_char_ns(u);

    for (int i = 0; i < size && u->lq_count < sizeof(u->lq); i++) {
        unsigned at = (u->lq_head + u->lq_count++) % sizeof(u->lq);

        u->line_free = MAX(u->line_free, now) + ch;
        u->lq[at] = buf[i];
        u->lq_at[at] = u->line_free;
    }
    uart_line_in(u, false);
    uart_update(u);
}

static bool uart_read(TjcX2 *s, hwaddr off, uint64_t *v)
{
    for (int i = 0; i < 2; i++) {
        TjcUart *u = &s->uart[i];

        if (off < u->base || off >= u->base + 0x100) {
            continue;
        }
        switch (off - u->base) {
        case 0x00:
            *v = 0;
            if (!u->count) {
                uart_line_in(u, false);
            }
            if (u->count) {
                *v = u->fifo[u->head];
                u->head = (u->head + 1) % sizeof(u->fifo);
                u->count--;
            }
            uart_update(u);
            return true;
        case 0x14:
            if (!u->count) {
                uart_line_in(u, false);
                uart_update(u);
            }
            *v = (u->count ? 0x20 : 0) | 0x80;
            return true;
        case 0x18:
            *v = MIN(u->count, 16);
            return true;
        }
        return false;
    }
    return false;
}

static bool uart_write(TjcX2 *s, hwaddr off, uint64_t v)
{
    for (int i = 0; i < 2; i++) {
        TjcUart *u = &s->uart[i];

        if (off < u->base || off >= u->base + 0x100) {
            continue;
        }
        s->regs[off / 4] = v;
        if (off - u->base == 0x00) {
            uint8_t c = v;

            qemu_chr_fe_write_all(&u->chr, &c, 1);
        }
        uart_update(u);
        return true;
    }
    return false;
}

/* ---- timers: channel n at 0x7000 + 0x100 * n: +0 mode, +0x0c enable (bit 0), +0x10 flags (write ones to clear),
 * +0x24 count, +0x28 prescaler, +0x2c reload. Channel 1's count (0x124) is the firmware's microsecond clock; channel 3
 * is its tick (IRQ 54, every (prescaler + 1) * (reload + 1) cycles of 200 MHz: 4 ms as the firmware sets it). */

static int64_t tim_period_ns(TjcX2 *s, int ch)
{
    uint32_t b = (TIM_BASE + ch * 0x100) / 4;
    uint64_t ticks = (uint64_t)(s->regs[b + 0x28 / 4] + 1) * (s->regs[b + 0x2c / 4] + 1);

    return ticks * 1000000000ULL / TJC_CPU_HZ;
}

static void tim_arm(TjcX2 *s, int ch)
{
    TjcTimer *t = &s->tim[ch];
    uint32_t ctrl = s->regs[(TIM_BASE + ch * 0x100 + 0x0c) / 4];
    int64_t p = tim_period_ns(s, ch);

    if (!t->t) {
        return;
    }
    if ((ctrl & 1) && p >= 1000) {
        timer_mod(t->t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + p);
    } else {
        timer_del(t->t);
    }
}

static void tim_expired(void *opaque)
{
    TjcTimer *t = opaque;
    TjcX2 *s = container_of(t, TjcX2, tim[t->ch]);

    s->regs[(TIM_BASE + t->ch * 0x100 + 0x10) / 4] |= 1;
    qemu_irq_raise(t->irq);
    tim_arm(s, t->ch);
}

static void tjc_flash_changed(TjcX2 *s);
static void tjc_busy(TjcX2 *s);
static void tjc_wdog_arm(TjcX2 *s);

/* ---- the serial flash: a SPI NOR chip behind the controller at 0x40001000
 *
 * 0x10 is the byte count, 0x08 the command word: opcode in bits 7:0, the phases in bits 15:8 (0x08 command, 0x04 an
 * address taken from the window offset, 0x40 data read back through the window, 0x80 data written through it), dummy
 * cycles and the address width above. So 0x0800 = command alone (a write to the window starts it), 0x4900 = command
 * and data read back (IDs, status), 0x8900 = command and data written (status registers; erases, whose address is sent
 * as data bytes), 0x4f00 / 0x4d00 = memory read (the first window access after the command word gives the address,
 * later ones stream on), 0x8d00 = page program at the window offset. 0x40001014 bit 8 + bits 7:0: the address's top
 * byte in 4-byte mode. The chip is a 32 MiB one of the common W25Q kind; its unique ID is ours (synthetic, "SCRIBBLR"),
 * not a real chip's. */

#define FL_JEDEC        0xef4019                /* a W25Q256-class chip */
#define FL_PH_ADDR      0x04
#define FL_PH_READ      0x40
#define FL_PH_WRITE     0x80
static const uint8_t fl_uid[8] = { 'S', 'C', 'R', 'I', 'B', 'B', 'L', 'R' };

static uint32_t flash_addr(TjcX2 *s, hwaddr addr)
{
    uint32_t bank = s->regs[(FL_BASE + 0x14) / 4];

    return ((bank & 0x100) ? (bank & 0xff) << 24 : 0) + (addr & 0xffffff);
}

static void flash_command(TjcX2 *s, uint32_t word)
{
    s->fl_cmd = word;
    s->fl_idx = 0;
    s->fl_addr = 0;
}

static uint8_t flash_reply(TjcX2 *s, uint8_t op, unsigned i)
{
    if (s->regs[0x19008 / 4] == 2) {
        return 0xff;                             /* the second chip select (shared with LCD pins): no chip there */
    }
    switch (op) {
    case 0x90:                                   /* 3 address bytes, then manufacturer and device */
        return i == 3 ? FL_JEDEC >> 16 : i == 4 ? (FL_JEDEC & 0xff) - 1 : 0;
    case 0x9f:
        return i < 3 ? FL_JEDEC >> (16 - 8 * i) : 0;
    case 0x4b:                                   /* 4 dummy bytes, then the unique ID */
        return i >= 4 && i < 12 ? fl_uid[i - 4] : 0;
    case 0x05:
        return s->fl_sr[0];
    case 0x35:
        return s->fl_sr[1];
    case 0x15:
        return s->fl_sr[2] | (s->fl_4byte ? 1 : 0);
    default:
        qemu_log_mask(LOG_UNIMP, "tjc: flash read command 0x%02x\n", op);
        return 0xff;
    }
}

static void flash_erase(TjcX2 *s, uint32_t at, uint32_t len)
{
    at &= ~(len - 1);
    if (at < s->flash_size) {
        memset(s->flash + at, 0xff, MIN(len, s->flash_size - at));
        tjc_flash_changed(s);
    }
    s->fl_sr[0] &= ~2;
}

static uint32_t flash_erase_size(uint8_t op)
{
    switch (op) {
    case 0x20: case 0x21: return 4 * KiB;
    case 0x52: return 32 * KiB;
    case 0xd8: case 0xdc: return 64 * KiB;
    default: return 0;
    }
}

static void flash_simple(TjcX2 *s, uint8_t op, uint32_t at)
{
    switch (op) {
    case 0x06: s->fl_sr[0] |= 2; return;
    case 0x04: s->fl_sr[0] &= ~2; return;
    case 0xb7: s->fl_4byte = true; return;
    case 0xe9: s->fl_4byte = false; return;
    case 0x60: case 0xc7: memset(s->flash, 0xff, s->flash_size); s->fl_sr[0] &= ~2; tjc_flash_changed(s); return;
    case 0x66: case 0x99: case 0xab: case 0xb9: case 0x38: case 0xff: return;
    }
    if (flash_erase_size(op)) {
        flash_erase(s, at, flash_erase_size(op));
        return;
    }
    qemu_log_mask(LOG_UNIMP, "tjc: flash command 0x%02x\n", op);
}

static uint64_t xip_read(void *opaque, hwaddr addr, unsigned size)
{
    TjcX2 *s = opaque;
    uint8_t ph = s->fl_cmd >> 8;
    uint64_t v = 0;

    tjc_busy(s);
    if ((ph & FL_PH_READ) && !(ph & FL_PH_ADDR)) {
        for (unsigned i = 0; i < size; i++) {
            v |= (uint64_t)flash_reply(s, s->fl_cmd & 0xff, s->fl_idx++) << (8 * i);
        }
        return v;
    }
    /* a memory read streams: the first access after the command word gives the address, later ones read on */
    if (s->fl_idx == 0) {
        s->fl_addr = flash_addr(s, addr);
    }
    uint32_t at = s->fl_addr + s->fl_idx;
    for (unsigned i = 0; i < size; i++) {
        v |= (uint64_t)(at + i < s->flash_size ? s->flash[at + i] : 0xff) << (8 * i);
    }
    s->fl_idx += size;
    if (!s->fl_seen[(at >> 16) & 0x3ff]) {
        s->fl_seen[(at >> 16) & 0x3ff] = 1;
        qemu_log_mask(LOG_UNIMP, "tjc: flash read in 64 KiB block 0x%08x (pc 0x%x)\n", at & ~0xffffu,
                      (unsigned)ARM_CPU(first_cpu)->env.regs[15]);
    }
    return v;
}

static void xip_write(void *opaque, hwaddr addr, uint64_t v, unsigned size)
{
    TjcX2 *s = opaque;
    uint8_t op = s->fl_cmd & 0xff;
    uint8_t ph = s->fl_cmd >> 8;
    uint32_t at = flash_addr(s, addr);

    if (!(ph & (FL_PH_READ | FL_PH_WRITE))) {
        flash_simple(s, op, at);
        return;
    }
    if (!(ph & FL_PH_WRITE)) {
        qemu_log_mask(LOG_GUEST_ERROR, "tjc: flash window write 0x%x in command 0x%x\n", (unsigned)addr, s->fl_cmd);
        return;
    }
    if (ph & FL_PH_ADDR) {                       /* page program: the window offset is the address */
        if (s->fl_sr[0] & 2) {
            for (unsigned i = 0; i < size; i++) {
                if (at + i < s->flash_size) {
                    s->flash[at + i] &= v >> (8 * i);
                }
            }
            tjc_flash_changed(s);
        }
        return;
    }
    for (unsigned i = 0; i < size; i++, s->fl_idx++) {
        uint8_t b = v >> (8 * i);
        unsigned alen = (op == 0x21 || op == 0xdc || s->fl_4byte) ? 4 : 3;

        switch (op) {
        case 0x01: case 0x31: case 0x11:         /* write status register 1 / 2 / 3 */
            s->fl_sr[op == 0x01 ? (s->fl_idx ? 1 : 0) : op == 0x31 ? 1 : 2] = b & (op == 0x01 && !s->fl_idx ? 0xfc : 0xff);
            s->fl_sr[0] &= ~2;
            break;
        case 0x20: case 0x21: case 0x52: case 0xd8: case 0xdc:   /* erase: the address follows as data, MSB first */
            s->fl_addr = (s->fl_addr << 8) | b;
            if (s->fl_idx + 1 == alen && (s->fl_sr[0] & 2)) {
                flash_erase(s, s->fl_addr, flash_erase_size(op));
            }
            break;
        case 0xff:                               /* leaving continuous read mode */
            break;
        default:
            qemu_log_mask(LOG_UNIMP, "tjc: flash write command 0x%02x\n", op);
            return;
        }
    }
}

static const MemoryRegionOps xip_ops = {
    .read = xip_read,
    .write = xip_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

#include "tjc_x2_display.c.inc"
#include "tjc_x2_touch.c.inc"

/* ---- idle: the firmware never sleeps (no WFI). With nothing to do it spins: its main loop checks its queues between
 * interrupt enables in the NVIC (its critical sections), and its delays read the microsecond clock (0x40007124). When
 * it has done only that for TJC_IDLE_AFTER, with no byte on its line for TJC_IDLE_QUIET, its processor is parked as a
 * WFI would park it, for TJC_IDLE_SLICE at a time or until the next byte on its line comes in, always just after an
 * enable (interrupts on); any interrupt (a byte, a touch, its 4 ms tick) wakes it at once. It sees the same registers and the true time throughout: its loop just
 * goes round less often, and a delay may end up to a slice late, as an interrupt on the real panel would make it.
 * The NVIC's enable and pending registers are watched through a window that passes every access on unchanged. */
#define TJC_IDLE_AFTER  (200 * SCALE_US)
#define TJC_IDLE_SLICE  (500 * SCALE_US)
#define TJC_IDLE_QUIET  (200 * SCALE_US)

static void tjc_busy(TjcX2 *s)
{
    s->poll_streak = false;
}

static void tjc_idle_wake(void *opaque)
{
    CPUState *cs = first_cpu;

    if (cs->halted) {
        cs->halted = 0;
        qemu_cpu_kick(cs);
    }
}

/* the firmware spun once more (read the clock, enabled an interrupt); `may_park`: interrupts are on here */
static void tjc_spin(TjcX2 *s, bool may_park)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!s->poll_streak) {
        s->poll_streak = true;
        s->poll_t0 = now;
        return;
    }
    int64_t until = now + TJC_IDLE_SLICE;

    if (!may_park || now - s->poll_t0 < TJC_IDLE_AFTER || now - s->rx_last < TJC_IDLE_QUIET ||
        s->uart[0].count || s->uart[1].count || s->touch_ready) {
        return;
    }
    for (int i = 0; i < 2; i++) {               /* woken when the next byte comes in, not later */
        if (s->uart[i].lq_count) {
            until = MIN(until, s->uart[i].lq_at[s->uart[i].lq_head]);
        }
    }
    if (until <= now) {
        return;
    }
    first_cpu->halted = 1;
    cpu_exit(first_cpu);
    timer_mod(s->idle_timer, until);
}

/* ---- the frame wait: having switched frame buffers, the firmware waits for the LCD controller's next frame interrupt
 * in a loop that only reads a flag in RAM, which the interrupt's handler sets. While QIDI's screen program keeps the
 * home page up to date that is about 60 times a second, 8-10 ms each time: a third to a half of the processor's time.
 * The processor's translator recognises such loops (target/arm, arm_spin_wait_hook: nothing but loads from RAM,
 * compares and tests, interrupts enabled). Only the processor writes this machine's RAM (the 2D engine too, but only
 * at once when the processor starts it), so only an interrupt can end such a loop: the processor is halted in it until
 * the next interrupt, as a WFI would halt it. The handler runs when it did before and the loop ends straight after;
 * any other interrupt (a byte, the 4 ms tick) is taken as before, and the loop waits on. With xindi keeping the home
 * page up to date the panel took 104 % of a host core before, 63 % with this. SCRIBBLER_SPIN_WAIT=0: as before. */
static bool tjc_spin_wait(CPUState *cs)
{
    return true;
}

/* ---- the peripheral space */

/* status bits the firmware waits on that the hardware sets at once here (what each waits for, from the code) */
static const struct { hwaddr off; uint32_t set, clear; } done_bits[] = {
    { 0x0004, 0x40, 0 },        /* system: memory controller started (after 0x40009058 bit 31) */
    { 0xc008, 0x1000, 0x1 },    /* touch converter: start (bit 0) over at once, conversion done (bit 12) */
};

static uint64_t io_read(void *opaque, hwaddr off, unsigned size)
{
    TjcX2 *s = opaque;

    uint64_t v = 0;
    hwaddr w = off & ~3;

    if (w != TIM_US) {
        tjc_busy(s);
    }
    if (uart_read(s, w, &v)) {
        return v >> (8 * (off & 3));
    }
    switch (w) {
    case TIM_US:
        v = (uint32_t)now_us();
        tjc_spin(s, false);
        return v >> (8 * (off & 3));
    case 0xa014:
        v = s->crc;
        break;
    case 0xa018:
        v = 1;                                  /* CRC done */
        break;
    case D2_BASE + 0x04:
        v = s->d2_isr;
        break;
    case SPI_BASE + 0x60:                       /* received byte: no SD card in the slot, its line stays high */
        v = 0xff;
        s->spi_rx = false;
        break;
    case SPI_BASE + 0x64:                       /* status: each byte is sent at once; bit 19 = a byte came in */
        v = 0x100 | (s->spi_rx ? 0x80000 : 0);
        break;
    case 0xc010:
        v = touch_adc(s);
        break;
    case R_SYS_PLLSTAT:
        v = s->regs[w / 4] | 0xff;          /* oscillators and PLLs ready */
        break;
    case R_SYS_CLKSEL:
        v = s->regs[w / 4] & ~0x100000;     /* clock switch done */
        break;
    default:
        v = tjc_is_port(w) && !(w & 0xfff) ? tjc_port_in(s, w) : s->regs[w / 4];
        for (int i = 0; i < ARRAY_SIZE(done_bits); i++) {
            if (done_bits[i].off == w) {
                v = (v | done_bits[i].set) & ~done_bits[i].clear;
            }
        }
        note(s, w, false, v);
        break;
    }
    return v >> (8 * (off & 3));
}

static void io_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    TjcX2 *s = opaque;
    hwaddr w = off & ~3;

    tjc_busy(s);
    if (size < 4) {
        uint32_t mask = (size == 1 ? 0xffu : 0xffffu) << (8 * (off & 3));

        v = (s->regs[w / 4] & ~mask) | ((v << (8 * (off & 3))) & mask);
    }
    if (uart_write(s, w, v)) {
        return;
    }
    if (w >= 0xa000 && w < 0xa020) {           /* CRC unit: 0x00 control (bit 0 = restart), 0x04 polynomial, 0x08 initial
                                                * value (also restarts), 0x0c one 32-bit word in, 0x14 result */
        s->regs[w / 4] = v;
        if (w == 0xa008 || (w == 0xa000 && (v & 1))) {
            s->crc = s->regs[0xa008 / 4];
        } else if (w == 0xa00c) {
            uint32_t poly = s->regs[0xa004 / 4] ? s->regs[0xa004 / 4] : 0x04c11db7;

            s->crc ^= v;
            for (int b = 0; b < 32; b++) {
                s->crc = (s->crc & 0x80000000u) ? (s->crc << 1) ^ poly : s->crc << 1;
            }
        }
        return;
    }
    if (w >= D2_BASE && w < D2_BASE + 0x400) {
        d2_write(s, w - D2_BASE, v);
        return;
    }
    if (w == SPI_BASE + 0x60) {                 /* a byte out, one in */
        s->spi_rx = true;
    }
    if (w >= LCD_BASE && w < LCD_BASE + 0x100) {
        lcd_write(s, w - LCD_BASE, v);
        return;
    }
    if (tjc_is_port(w)) {
        tjc_port_write(s, w, v);
    }
    if (w == 0x8000) {                          /* watchdog key */
        if (v == 0xcccc || (v == 0xaaaa && timer_pending(s->wdog_timer))) {
            s->regs[0x8000 / 4] = 0;
            tjc_wdog_arm(s);
        }
        return;
    }
    if (w == FL_BASE + 0x08) {
        s->regs[w / 4] = v;
        flash_command(s, v);
        return;
    }
    if (w >= TIM_BASE && w < TIM_BASE + 0x800) {
        int ch = (w - TIM_BASE) / 0x100;
        hwaddr r = (w - TIM_BASE) % 0x100;

        if (r == 0x10) {                       /* write ones to clear */
            s->regs[w / 4] &= ~v;
            if (s->tim[ch].irq) {
                qemu_irq_lower(s->tim[ch].irq);
            }
            return;
        }
        s->regs[w / 4] = v;
        if (r == 0x0c || r == 0x28 || r == 0x2c) {
            tim_arm(s, ch);
        }
        note(s, w, true, v);
        return;
    }
    s->regs[w / 4] = v;
    note(s, w, true, v);
}

static const MemoryRegionOps io_ops = {
    .read = io_read,
    .write = io_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/* ---- cache controller at 0xe0042000: +0x0c line invalidate, +0x24 control, +0x100 enable, +0x104 status (2 = on) */

static uint64_t cache_read(void *opaque, hwaddr off, unsigned size)
{
    TjcX2 *s = opaque;

    if (off == 0x104) {
        return 2;
    }
    return off < sizeof(s->cache_regs) ? s->cache_regs[off / 4] : 0;
}

static void cache_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    TjcX2 *s = opaque;

    if (off < sizeof(s->cache_regs)) {
        s->cache_regs[off / 4] = v;
    }
}

static const MemoryRegionOps cache_ops = {
    .read = cache_read,
    .write = cache_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

/* ---- the panel's factory records, made here: OUR OWN synthetic content (scribbler's), not copied from any panel.
 *
 * The firmware reads two 0x80-byte records from flash: "GFYR" at 0x110000 (its first 0x24 bytes: the model string, 20
 * bytes, then the fields the firmware itself defaults to when the record is missing) and "DSDR" at 0x110800, the
 * registration (8 bytes of serial number, then three check words, each the CRC unit's over the flash chip's unique ID
 * from its own initial value). Each record: 0x7c bytes XOR (0x0f + i), then a CRC word (the CRC unit's, over the
 * plain record's 31 words, the unique ID's 2 words and the tag's word). */

static uint32_t crc_words(uint32_t crc, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i + 4 <= n; i += 4) {
        crc ^= ldl_le_p(p + i);
        for (int b = 0; b < 32; b++) {
            crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04c11db7 : crc << 1;
        }
    }
    return crc;
}

static void tjc_record(TjcX2 *s, uint32_t at, const char *tag, const uint8_t *body)
{
    uint8_t rec[0x80];
    uint32_t crc;

    memcpy(rec, body, 0x7c);
    for (int i = 0; i < 0x7c; i++) {
        rec[i] ^= (uint8_t)(0x0f + i);
    }
    crc = crc_words(0xffffffff, rec, 0x7c);
    crc = crc_words(crc, fl_uid, 8);
    crc = crc_words(crc, (const uint8_t *)tag, 4);
    stl_le_p(rec + 0x7c, crc);
    memcpy(s->flash + at, rec, sizeof(rec));
}

/* The settings block ("MMDF", 0x200 bytes at 0x120000 and 0x130000, each with a copy 0x800 on), as a panel has it after
 * its program was downloaded and its touch screen calibrated: calibration (13 bytes) at 0x00 and 0x80, the settings at
 * 0x0d (first byte 1 = a program was downloaded whole; then the firmware's own defaults), CRC word at 0x1fc. The
 * calibration matches this machine's touch screen: x = 25000 * adc_x / 100000 - 100, y = 20000 * adc_y / 100000 - 80. */

static void tjc_settings_block(TjcX2 *s)
{
    static const uint8_t settings[0x1c] = {
        0x01, 0x64, 0x00, 0x00, 0x80, 0x25, 0x00, 0x00, 0x64, 0x07, 0x07, 0x07, 0x07, 0x07,
        0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    uint8_t blk[0x200], cal[13];
    uint32_t crc;

    memset(cal, 0, sizeof(cal));
    stl_le_p(cal + 0, 25000);
    stl_le_p(cal + 4, 20000);
    stw_le_p(cal + 8, (uint16_t)-100);
    stw_le_p(cal + 10, (uint16_t)-80);
    memset(blk, 0xff, sizeof(blk));
    memcpy(blk, cal, sizeof(cal));
    memcpy(blk + 0x0d, settings, sizeof(settings));
    memcpy(blk + 0x80, cal, sizeof(cal));
    crc = crc_words(0xffffffff, blk, 0x1fc);
    crc = crc_words(crc, (const uint8_t *)"MMDF", 4);
    stl_le_p(blk + 0x1fc, crc);
    for (int i = 0; i < 4; i++) {
        memcpy(s->flash + TJC_FLASH_SETTINGS + (i / 2) * 0x10000 + (i % 2) * 0x800, blk, sizeof(blk));
    }
}

static void tjc_factory_records(TjcX2 *s)
{
    static const char mark[] = "scribbler: synthetic factory record";
    uint8_t body[0x7c];

    const char *model = s->model ? s->model : TJC_DEFAULT_MODEL;

    s->touch_kind = model[strlen(model) - 1] == 'R' ? TOUCH_RES : model[strlen(model) - 1] == 'N' ? TOUCH_NONE
                    : s->touch && !strcmp(s->touch, "ft") ? TOUCH_FT : TOUCH_GT;
    memset(body, 0, sizeof(body));
    strncpy((char *)body, model, 0x13);
    stw_le_p(body + 0x14, 0x0701);               /* the firmware's own defaults for the fields after the name */
    stw_le_p(body + 0x16, s->touch_kind);       /* the touch screen: 1 resistive, 2 / 3 capacitive (see touch.c.inc) */
    stl_le_p(body + 0x18, 0x12c);
    stl_le_p(body + 0x1c, 0xffffffff);
    stl_le_p(body + 0x20, 0xffffffff);
    memcpy(body + 0x40, mark, sizeof(mark));
    tjc_record(s, TJC_FLASH_RECORDS, "GFYR", body);

    static const uint32_t reg_seeds[3] = { 0x6ccee, 0x89d55, 0x15bea };

    memset(body, 0, sizeof(body));
    memcpy(body, "SCRIBBLR", 8);                 /* the panel's serial number (comok shows it): ours */
    for (int i = 0; i < 3; i++) {
        stl_le_p(body + 8 + 4 * i, crc_words(reg_seeds[i], fl_uid, 8));
    }
    memcpy(body + 0x40, mark, sizeof(mark));
    tjc_record(s, TJC_FLASH_RECORDS + 0x800, "DSDR", body);
}

/* ---- the stand-in for the boot code */

/* the panel's flash, kept in flash=FILE when given: written back a second after the firmware last changed it */
static void tjc_flash_save(TjcX2 *s)
{
    GError *gerr = NULL;

    if (!s->flash_file || !s->flash_dirty) {
        return;
    }
    s->flash_dirty = false;
    if (!g_file_set_contents(s->flash_file, (const gchar *)s->flash, s->flash_size, &gerr)) {
        warn_report("tjc-x2: saving the panel's flash: %s", gerr->message);
        g_error_free(gerr);
    }
}

static void tjc_flash_save_timer(void *opaque)
{
    tjc_flash_save(opaque);
}

static void tjc_flash_exit(Notifier *n, void *data)
{
    tjc_flash_save(container_of(n, TjcX2, flash_exit));
}

static void tjc_flash_changed(TjcX2 *s)
{
    s->flash_dirty = true;
    if (s->flash_file && s->flash_timer) {
        timer_mod(s->flash_timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + 1000);
    }
}

/* ---- the stand-in for the boot code: the flash as the panel has it, the firmware from the program in it */

#define TJC_FW_MAX      (512 * KiB)      /* the firmware's room (the firmware's own copies of itself are this size) */

/* the panel firmware of the screen program in flash, as the boot code leaves it at address 0 (TJC_FW_MAX bytes) */
static bool tjc_firmware(TjcX2 *s, uint8_t *out)
{
    const uint8_t *prog = s->flash + TJC_FLASH_PROGRAM;
    uint32_t fw_at = TJC_RES_TABLE + ldl_le_p(prog + TJC_RES_TABLE + 12);
    uint32_t fw_len = ldl_le_p(prog + TJC_RES_TABLE + 16), key = fw_len - 8;

    if (prog[3] != 'T' || fw_len < 0x200 || fw_len - 8 > TJC_FW_MAX ||
        fw_at + fw_len > s->flash_size - TJC_FLASH_PROGRAM) {
        return false;
    }
    memset(out, 0, TJC_FW_MAX);
    for (uint32_t i = 8; i + 4 <= fw_len; i += 4) {
        uint32_t at = i - 8;                     /* address in the image */
        bool header = at >= TJC_FW_HDR && at < TJC_FW_HDR + TJC_FW_HDR_LEN;

        stl_le_p(out + at, ldl_le_p(prog + fw_at + i) ^ (header ? 0 : key));
    }
    return true;
}

/* the watchdog (0x40008000, the firmware uses it only to restart itself, after a download): 0x00 key (0x5555 unlock,
 * 0xaaaa reload, 0xcccc start), 0x04 prescaler (4 << n of the 32 kHz clock), 0x08 reload. On expiry the panel
 * restarts: its boot code runs the program now in flash. */
static void tjc_wdog_arm(TjcX2 *s)
{
    uint32_t psc = 4 << MIN(s->regs[0x8004 / 4] & 7, 6), reload = (s->regs[0x8008 / 4] & 0xfff) + 1;

    timer_mod(s->wdog_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + (int64_t)psc * reload * NANOSECONDS_PER_SECOND / 32000);
}

static void tjc_wdog_expired(void *opaque)
{
    TjcX2 *s = opaque;
    uint8_t *rom = rom_ptr(0, TJC_FW_MAX);

    if (rom && !tjc_firmware(s, rom)) {
        warn_report("tjc-x2: no panel firmware in the program in flash; the panel restarts with the one it had");
    }
    qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
}

/* the panel's own devices at a restart (its flash keeps what it holds) */
static void tjc_reset(void *opaque)
{
    TjcX2 *s = opaque;

    memset(s->regs, 0, sizeof(s->regs));
    memset(s->port_out, 0, sizeof(s->port_out));
    for (int i = 0; i < 2; i++) {
        s->uart[i].count = 0;
        s->uart[i].head = 0;
        s->uart[i].lq_count = 0;
        s->uart[i].lq_head = 0;
        timer_del(s->uart[i].rx_timer);
    }
    for (int i = 0; i < ARRAY_SIZE(s->tim); i++) {
        if (s->tim[i].t) {
            timer_del(s->tim[i].t);
        }
    }
    timer_del(s->wdog_timer);
    s->fl_cmd = s->fl_idx = s->fl_addr = 0;
    s->fl_4byte = false;
    s->d2_isr = 0;
    s->spi_rx = false;
    s->poll_streak = false;
    s->i2c_state = I2C_IDLE;
    s->i2c_sda = 1;
    s->touch_ready = false;
}

static void tjc_load(TjcX2 *s)
{
    gchar *raw;
    gsize len;
    GError *gerr = NULL;
    uint8_t *fw;

    s->flash_size = 32 * MiB;
    s->flash = g_malloc(s->flash_size);
    memset(s->flash, 0xff, s->flash_size);
    if (s->flash_file && g_file_test(s->flash_file, G_FILE_TEST_EXISTS)) {
        if (!g_file_get_contents(s->flash_file, &raw, &len, &gerr)) {
            error_report("tjc-x2: %s", gerr->message);
            exit(1);
        }
        if (len != s->flash_size) {
            error_report("tjc-x2: %s is not the panel's flash (%u bytes)", s->flash_file, s->flash_size);
            exit(1);
        }
        memcpy(s->flash, raw, len);
        g_free(raw);
    } else {
        if (!s->tft) {
            error_report("tjc-x2: tft=FILE (the screen program) is needed, or flash=FILE of an earlier run");
            exit(1);
        }
        if (!g_file_get_contents(s->tft, &raw, &len, &gerr)) {
            error_report("tjc-x2: %s", gerr->message);
            exit(1);
        }
        if (len < TJC_RES_TABLE + 24 || raw[3] != 'T') {
            error_report("tjc-x2: %s is not a TJC screen program", s->tft);
            exit(1);
        }
        if (len > s->flash_size - TJC_FLASH_PROGRAM) {
            error_report("tjc-x2: %s does not fit the panel's flash", s->tft);
            exit(1);
        }
        memcpy(s->flash + TJC_FLASH_PROGRAM, raw, len);
        g_free(raw);
        tjc_settings_block(s);
        s->flash_dirty = true;
    }
    tjc_factory_records(s);                      /* the panel's identity: always as the options say */

    if (s->sim_on) {
        return;                                  /* no processor: the program is read by tjc_x2_sim.c.inc */
    }
    fw = g_malloc(TJC_FW_MAX);
    if (!tjc_firmware(s, fw)) {
        error_report("tjc-x2: the panel's flash holds no screen program with a panel firmware");
        exit(1);
    }
    rom_add_blob_fixed("tjc-firmware", fw, TJC_FW_MAX, 0);
    g_free(fw);
}

#include "tjc_x2_sim.c.inc"

/* the window over the NVIC's enable / pending registers (0xe000e100..0xe000e2ff): every access goes on to the NVIC */
static MemTxResult nvic_watch_read(void *opaque, hwaddr off, uint64_t *v, unsigned size, MemTxAttrs attrs)
{
    TjcX2 *s = opaque;

    return memory_region_dispatch_read(&s->armv7m.nvic.sysregmem, 0x100 + off, v, size_memop(size) | MO_LE, attrs);
}

static MemTxResult nvic_watch_write(void *opaque, hwaddr off, uint64_t v, unsigned size, MemTxAttrs attrs)
{
    TjcX2 *s = opaque;
    MemTxResult r = memory_region_dispatch_write(&s->armv7m.nvic.sysregmem, 0x100 + off, v, size_memop(size) | MO_LE,
                                                 attrs);

    if (off < 0x80) {
        tjc_spin(s, true);                      /* an enable: interrupts on again */
    } else if (off >= 0x100) {
        tjc_busy(s);                            /* pending set / cleared: something is going on */
    }
    return r;
}

static const MemoryRegionOps nvic_watch_ops = {
    .read_with_attrs = nvic_watch_read,
    .write_with_attrs = nvic_watch_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

static void tjc_init(MachineState *machine)
{
    TjcX2 *s = TJC_X2_MACHINE(machine);
    MemoryRegion *sys = get_system_memory();
    DeviceState *armv7m;

    if (g_strcmp0(scribbler_getenv("TJC_SIM"), "1") == 0) {
        s->sim_on = true;
    }
    tjc_load(s);
    if (s->sim_on) {
        tjc_sim_init(s);
        s->flash_timer = timer_new_ms(QEMU_CLOCK_REALTIME, tjc_flash_save_timer, s);
        s->flash_exit.notify = tjc_flash_exit;
        qemu_add_exit_notifier(&s->flash_exit);
        if (s->flash_dirty) {
            tjc_flash_changed(s);
        }
        return;
    }

    memory_region_init_ram(&s->sdram, NULL, "tjc.sdram", TJC_SDRAM_SIZE, &error_fatal);
    memory_region_add_subregion(sys, 0, &s->sdram);
    memory_region_init_alias(&s->sdram_alias, NULL, "tjc.sdram-dma", &s->sdram, 0, TJC_SDRAM_SIZE);
    memory_region_add_subregion(sys, 0xc0000000, &s->sdram_alias);
    memory_region_init_ram(&s->sram, NULL, "tjc.sram", 512 * KiB, &error_fatal);
    memory_region_add_subregion(sys, 0x20000000, &s->sram);
    memory_region_init_io(&s->xip, NULL, &xip_ops, s, "tjc.flash-window", TJC_XIP_SIZE);
    memory_region_add_subregion(sys, TJC_XIP_BASE, &s->xip);
    memory_region_init_io(&s->io, NULL, &io_ops, s, "tjc.io", TJC_IO_SIZE);
    memory_region_add_subregion(sys, TJC_IO_BASE, &s->io);
    create_unimplemented_device("tjc.io-rest", TJC_IO_BASE + TJC_IO_SIZE, 0x20000000 - TJC_IO_SIZE);

    s->sysclk = clock_new(OBJECT(machine), "SYSCLK");
    clock_set_hz(s->sysclk, TJC_CPU_HZ);
    object_initialize_child(OBJECT(machine), "armv7m", &s->armv7m, TYPE_ARMV7M);
    armv7m = DEVICE(&s->armv7m);
    qdev_prop_set_uint32(armv7m, "num-irq", TJC_NIRQ);
    qdev_prop_set_uint8(armv7m, "num-prio-bits", 4);
    qdev_prop_set_string(armv7m, "cpu-type", machine->cpu_type);
    qdev_connect_clock_in(armv7m, "cpuclk", s->sysclk);
    object_property_set_link(OBJECT(armv7m), "memory", OBJECT(sys), &error_abort);
    sysbus_realize(SYS_BUS_DEVICE(armv7m), &error_fatal);
    armv7m_load_kernel(s->armv7m.cpu, NULL, 0, TJC_SDRAM_SIZE);  /* (no file: only the processor's reset at a restart) */
    /* the firmware reads its devices in the middle of nearly every block, and none of this machine's devices changes
     * the address space once it runs: the access is done in place and the block runs on (cputlb.c tcg_io_in_place;
     * an interrupt the access raises is taken at the block's end, as a timer's is). SCRIBBLER_IO_IN_PLACE=0: QEMU's way */
    tcg_io_in_place = g_strcmp0(scribbler_getenv("IO_IN_PLACE"), "0") != 0;

    memory_region_init_io(&s->cache, NULL, &cache_ops, s, "tjc.cache", 0x1000);
    memory_region_add_subregion_overlap(&s->armv7m.container, 0xe0042000, &s->cache, 10);
    memory_region_init_io(&s->nvic_watch, NULL, &nvic_watch_ops, s, "tjc.nvic-watch", 0x200);
    memory_region_add_subregion_overlap(&s->armv7m.container, 0xe000e100, &s->nvic_watch, 10);

    static const struct { uint32_t base; int irq; } uarts[2] = { { 0x6000, 20 }, { 0x42000, 62 } };
    for (int i = 0; i < 2; i++) {
        TjcUart *u = &s->uart[i];

        u->m = s;
        u->base = uarts[i].base;
        u->irq = qdev_get_gpio_in(armv7m, uarts[i].irq);
        u->rx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, uart_rx_due, u);
        qemu_chr_fe_init(&u->chr, serial_hd(i), &error_abort);
        qemu_chr_fe_set_handlers(&u->chr, uart_can_receive, uart_receive, NULL, NULL, u, NULL, true);
    }
    s->tim[3].ch = 3;
    s->tim[3].irq = qdev_get_gpio_in(armv7m, 54);
    s->tim[3].t = timer_new_ns(QEMU_CLOCK_VIRTUAL, tim_expired, &s->tim[3]);
    tjc_display_init(s, NULL, armv7m);
    tjc_touch_init(s);
    s->idle_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, tjc_idle_wake, s);
    if (g_strcmp0(scribbler_getenv("SPIN_WAIT"), "0") != 0) {
        arm_spin_wait_hook = tjc_spin_wait;     /* "the frame wait" above */
    }
    s->wdog_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, tjc_wdog_expired, s);
    qemu_register_reset(tjc_reset, s);
    s->flash_timer = timer_new_ms(QEMU_CLOCK_REALTIME, tjc_flash_save_timer, s);
    s->flash_exit.notify = tjc_flash_exit;
    qemu_add_exit_notifier(&s->flash_exit);
    if (s->flash_dirty) {
        tjc_flash_changed(s);
    }
}

static char *tjc_get_tft(Object *obj, Error **errp)
{
    return g_strdup(TJC_X2_MACHINE(obj)->tft);
}

static void tjc_set_tft(Object *obj, const char *v, Error **errp)
{
    g_free(TJC_X2_MACHINE(obj)->tft);
    TJC_X2_MACHINE(obj)->tft = g_strdup(v);
}

static char *tjc_get_model(Object *obj, Error **errp)
{
    return g_strdup(TJC_X2_MACHINE(obj)->model);
}

static void tjc_set_model(Object *obj, const char *v, Error **errp)
{
    size_t n = strlen(v);

    if (n < 15 || n > 16 || !strchr("RNC", v[n - 1])) {
        error_setg(errp, "tjc-x2: model %s: the panel firmware takes 15-16 characters ending in R, N or C "
                   "(e.g. TJC8048X250_011C, TJC8048X250_011R)", v);
        return;
    }
    g_free(TJC_X2_MACHINE(obj)->model);
    TJC_X2_MACHINE(obj)->model = g_strdup(v);
}

static char *tjc_get_touch(Object *obj, Error **errp)
{
    return g_strdup(TJC_X2_MACHINE(obj)->touch);
}

static void tjc_set_touch(Object *obj, const char *v, Error **errp)
{
    if (strcmp(v, "gt") && strcmp(v, "ft")) {
        error_setg(errp, "tjc-x2: touch=gt or touch=ft");
        return;
    }
    g_free(TJC_X2_MACHINE(obj)->touch);
    TJC_X2_MACHINE(obj)->touch = g_strdup(v);
}

static char *tjc_get_flash(Object *obj, Error **errp)
{
    return g_strdup(TJC_X2_MACHINE(obj)->flash_file);
}

static void tjc_set_flash(Object *obj, const char *v, Error **errp)
{
    g_free(TJC_X2_MACHINE(obj)->flash_file);
    TJC_X2_MACHINE(obj)->flash_file = g_strdup(v);
}

static bool tjc_get_sim(Object *obj, Error **errp)
{
    return TJC_X2_MACHINE(obj)->sim_on;
}

static void tjc_set_sim(Object *obj, bool v, Error **errp)
{
    TJC_X2_MACHINE(obj)->sim_on = v;
}

static void tjc_class_init(ObjectClass *oc, const void *data)
{
    static const char * const valid_cpu_types[] = { ARM_CPU_TYPE_NAME("cortex-m4"), NULL };
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "TJC X2-series serial touch panel (the QIDI Plus 4's screen): its processor running the panel "
               "firmware from the screen program (tft=FILE)";
    mc->init = tjc_init;
    mc->valid_cpu_types = valid_cpu_types;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-m4");
    mc->default_cpus = mc->min_cpus = mc->max_cpus = 1;
    mc->no_floppy = mc->no_cdrom = mc->no_parallel = 1;
    object_class_property_add_str(oc, "tft", tjc_get_tft, tjc_set_tft);
    object_class_property_add_str(oc, "model", tjc_get_model, tjc_set_model);
    object_class_property_set_description(oc, "model", "The panel's model in its (synthetic) factory record. Default "
                                          "TJC8048X250_011C (the Plus 4's: capacitive); TJC8048X250_011R is the resistive kind");
    object_class_property_add_str(oc, "flash", tjc_get_flash, tjc_set_flash);
    object_class_property_set_description(oc, "flash", "A file that keeps the panel's serial flash (32 MiB) between runs: "
                                          "made from tft= when it does not exist, then the panel runs what is in it");
    object_class_property_add_str(oc, "touch", tjc_get_touch, tjc_set_touch);
    object_class_property_set_description(oc, "touch", "Which protocol the capacitive touch controller speaks: gt "
                                          "(Goodix-style, I2C 0x5d; the default) or ft (FocalTech-style, 0x38)");
    object_class_property_set_description(oc, "tft", "The screen program (.tft) as stored in the panel's flash");
    object_class_property_add_bool(oc, "sim", tjc_get_sim, tjc_set_sim);
    object_class_property_set_description(oc, "sim", "Simulated: no processor or panel firmware; our own code runs "
                                          "the screen program in the flash (not yet as faithful as the emulated panel)");
}

static const TypeInfo tjc_types[] = {
    {
        .name = TYPE_TJC_X2_MACHINE,
        .parent = TYPE_MACHINE,
        .instance_size = sizeof(TjcX2),
        .class_init = tjc_class_init,
        .interfaces = arm_machine_interfaces,
    },
};

DEFINE_TYPES(tjc_types)
