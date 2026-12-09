/*
 * The debug port's model without an emulator around it: the wire (scribbler_swd.h), the debug
 * port and its access port, and a GD32F30x's flash controller (../arm/gd32_fmc.h), driven the
 * way a program on the board drives the two pins - one bit at a time.
 *
 *     cc -o t scribbler_swd_test.c && ./t
 *
 * The host's side below works the pins as the nocry project's nocry-mcu does on a K1 (it is
 * written from that program's order of pin operations, not from its code): to send a bit it
 * sets SWDIO, raises SWCLK and lowers it; to take one it reads SWDIO first and then clocks.
 * A request is 8 bits, then SWDIO is let go, one clock, three ACK bits; a read takes 32 bits,
 * the parity and one more clock; a write one more clock, 32 bits and the parity; 8 clocks
 * with SWDIO low follow every transaction.  Everything is run twice, with a clock period of
 * 2 ns and of 20 us of the host's time: nothing in the model may depend on it but how many
 * polls a flash operation's BUSY takes.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include "scribbler_swd.h"
#include "../arm/gd32_fmc.h"

static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; printf("FAILED %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- a chip: 512 KiB of flash, 64 KiB of memory, the flash controller, the core's debug registers ---- */

#define FLASH_SIZE  (512 * 1024)
#define RAM_SIZE    (64 * 1024)

typedef struct Chip {
    uint8_t flash[FLASH_SIZE], ram[RAM_SIZE];
    Gd32Fmc fmc;
    uint32_t dhcsr, demcr;
    bool halted, reset_seen;
    unsigned resets;
    int64_t now;                /* the host's time, ns */
} Chip;

static void chip_reset(Chip *c)
{
    gd32_fmc_reset(&c->fmc);
    c->resets++;
    c->reset_seen = true;
    c->halted = (c->dhcsr & 1) && ((c->demcr & 1) || (c->dhcsr & 2));
}

static bool chip_read(void *opaque, uint32_t addr, unsigned size, uint32_t *val)
{
    Chip *c = opaque;
    const uint8_t *p = NULL;
    unsigned i;

    *val = 0;
    if (addr >= 0x08000000 && addr + size <= 0x08000000 + FLASH_SIZE) {
        p = c->flash + (addr - 0x08000000);
    } else if (addr >= 0x20000000 && addr + size <= 0x20000000 + RAM_SIZE) {
        p = c->ram + (addr - 0x20000000);
    } else if (addr == 0x1ffff7e0) {
        *val = (FLASH_SIZE / 1024) | 0xffff0000;
        return true;
    } else if (addr >= 0x40022000 && addr < 0x40022400 && size == 4) {
        *val = gd32_fmc_read(&c->fmc, addr - 0x40022000, 1, c->now);
        return true;
    } else if (addr == 0xe000edf0) {
        *val = (c->dhcsr & 0xf) | 1u << 16 | (uint32_t)c->halted << 17 | (uint32_t)c->reset_seen << 25;
        c->reset_seen = false;
        return true;
    } else if (addr == 0xe000edfc) {
        *val = c->demcr;
        return true;
    } else {
        return false;
    }
    for (i = 0; i < size; i++) {
        *val |= (uint32_t)p[i] << (8 * i);
    }
    return true;
}

static bool chip_write(void *opaque, uint32_t addr, unsigned size, uint32_t val)
{
    Chip *c = opaque;
    unsigned i;

    if (addr >= 0x08000000 && addr + size <= 0x08000000 + FLASH_SIZE) {
        gd32_fmc_program(&c->fmc, addr - 0x08000000, val, size, 1, c->now);
    } else if (addr >= 0x20000000 && addr + size <= 0x20000000 + RAM_SIZE) {
        for (i = 0; i < size; i++) {
            c->ram[addr - 0x20000000 + i] = val >> (8 * i);
        }
    } else if (addr >= 0x40022000 && addr < 0x40022400 && size == 4) {
        return gd32_fmc_write(&c->fmc, addr - 0x40022000, val, 1, c->now);
    } else if (addr == 0xe000edf0) {
        if (val >> 16 == 0xa05f) {
            c->dhcsr = val & 1 ? val & 0xf : 0;
            c->halted = (c->dhcsr & 3) == 3;
        }
    } else if (addr == 0xe000edfc) {
        c->demcr = val;
    } else if (addr == 0xe000ed0c) {
        if (val >> 16 == 0x05fa && (val & 4)) {
            chip_reset(c);
        }
    } else {
        return false;
    }
    return true;
}

/* ---- the bench: a chip, its port, the wire, and a host with two pins ---- */

typedef struct Bench {
    Chip chip;
    SwdDp dp;
    SwdWire wire;
    bool io_out, io_level;      /* the host's SWDIO: an output, at this level */
    int64_t period;             /* of SWCLK, ns */
    uint64_t clocks;
} Bench;

static unsigned bench_xfer(void *opaque, unsigned op, uint32_t arg, uint32_t extra, uint32_t *data)
{
    Bench *b = opaque;

    return swd_dp_op(&b->dp, op, arg, extra, data);
}

static void clock_once(Bench *b)
{
    b->chip.now += b->period;
    b->clocks++;
    swd_wire_clock(&b->wire, b->io_out, b->io_level);
}

static void wb(Bench *b, int bit)
{
    b->io_level = bit;
    clock_once(b);
}

static int rb(Bench *b)
{
    int bit = b->io_out ? b->io_level : b->wire.drive ? b->wire.level : 1;      /* let go: the pull-up */

    clock_once(b);
    return bit;
}

static void wbs(Bench *b, uint32_t v, int n)
{
    while (n--) {
        wb(b, v & 1);
        v >>= 1;
    }
}

static uint32_t rbs(Bench *b, int n)
{
    uint32_t v = 0;
    int i;

    for (i = 0; i < n; i++) {
        v |= (uint32_t)rb(b) << i;
    }
    return v;
}

enum { BAD_NONE, BAD_REQ_PARITY, BAD_DATA_PARITY };

/* one transaction; the ACK, or 8 for a read whose parity was wrong */
static int sx_bad(Bench *b, int ap, int rnw, int a, uint32_t *d, int bad)
{
    int a2 = a >> 2 & 1, a3 = a >> 3 & 1, par = (ap + rnw + a2 + a3) & 1, ack;

    if (bad == BAD_REQ_PARITY) {
        par ^= 1;
    }
    wbs(b, 1 | ap << 1 | rnw << 2 | a2 << 3 | a3 << 4 | par << 5 | 1u << 7, 8);
    b->io_out = false;
    rb(b);
    ack = rbs(b, 3);
    if (ack == 1) {
        if (rnw) {
            uint32_t v = rbs(b, 32);
            int p = rb(b);

            rb(b);
            b->io_out = true;
            if ((__builtin_popcount(v) & 1) != p) {
                wbs(b, 0, 8);
                return 8;
            }
            *d = v;
        } else {
            rb(b);
            b->io_out = true;
            wbs(b, *d, 32);
            wb(b, (__builtin_popcount(*d) & 1) ^ (bad == BAD_DATA_PARITY));
        }
    } else {
        rb(b);
        b->io_out = true;
    }
    wbs(b, 0, 8);
    return ack;
}

static int sx(Bench *b, int ap, int rnw, int a, uint32_t *d)
{
    return sx_bad(b, ap, rnw, a, d, BAD_NONE);
}

static void line_reset(Bench *b)
{
    b->io_out = true;
    wbs(b, ~0u, 32);
    wbs(b, ~0u, 28);
    wbs(b, 0, 8);
}

/* as a debugger opens the port: reset, JTAG-to-SWD, reset, DPIDR, errors cleared, power up, the access port's CSW */
static int port_open(Bench *b, uint32_t *idcode)
{
    uint32_t v = 0, x;
    int i;

    b->io_out = true;
    wbs(b, ~0u, 32);
    wbs(b, ~0u, 28);
    wbs(b, 0xe79e, 16);
    line_reset(b);
    if (sx(b, 0, 1, 0, idcode) != 1) {
        return -1;
    }
    x = 0x1e;
    sx(b, 0, 0, 0, &x);
    x = 0x50000000;
    sx(b, 0, 0, 4, &x);
    for (i = 0; i < 100; i++) {
        if (sx(b, 0, 1, 4, &v) == 1 && (v & 0xa0000000u) == 0xa0000000u) {
            break;
        }
    }
    x = 0;
    sx(b, 0, 0, 8, &x);
    x = 0x23000012;
    return i < 100 && sx(b, 1, 0, 0, &x) == 1 ? 0 : -1;
}

static int w32(Bench *b, uint32_t addr, uint32_t v)
{
    uint32_t x = addr;

    if (sx(b, 1, 0, 4, &x) != 1) {
        return -1;
    }
    x = v;
    return sx(b, 1, 0, 0xc, &x) == 1 ? 0 : -1;
}

static int r32(Bench *b, uint32_t addr, uint32_t *v)
{
    uint32_t x = addr, d;

    return sx(b, 1, 0, 4, &x) == 1 && sx(b, 1, 1, 0xc, &d) == 1 && sx(b, 0, 1, 0xc, v) == 1 ? 0 : -1;
}

/* a run of words: TAR, a first read for nothing (posted), the words, the last one from RDBUFF; 1 KiB per TAR */
static int read_mem(Bench *b, uint32_t addr, uint8_t *out, uint32_t len)
{
    uint32_t off;

    for (off = 0; off < len; off += 1024) {
        uint32_t w, dummy, x = addr + off;
        int nw = (len - off >= 1024 ? 1024 : len - off) / 4, i;

        if (sx(b, 1, 0, 4, &x) != 1 || sx(b, 1, 1, 0xc, &dummy) != 1) {
            return -1;
        }
        for (i = 0; i < nw; i++) {
            if ((i < nw - 1 ? sx(b, 1, 1, 0xc, &w) : sx(b, 0, 1, 0xc, &w)) != 1) {
                return -1;
            }
            memcpy(out + off + 4 * i, &w, 4);
        }
    }
    return 0;
}

#define FMC_KEY     0x40022004u
#define FMC_STAT    0x4002200cu
#define FMC_CTL     0x40022010u
#define FMC_ADDR    0x40022014u
#define DHCSR       0xe000edf0u
#define DEMCR       0xe000edfcu
#define AIRCR       0xe000ed0cu

/* polls BUSY; how many polls it took, -1: it never ended */
static int fmc_wait(Bench *b, uint32_t *st)
{
    int polls;

    for (polls = 1; polls < 20000000; polls++) {
        if (r32(b, FMC_STAT, st)) {
            return -1;
        }
        if (!(*st & 1)) {
            return polls;
        }
    }
    return -1;
}

/* the host waits without clocking (a program's delay loop) */
static void host_waits(Bench *b, int64_t ns)
{
    b->chip.now += ns;
}

/*
 * A whole image put into the chip as nocry-mcu does it: the core halted at its reset, the
 * controller unlocked, each page that differs erased if it must be and written in half words
 * with the address counting up, read back; then locked, let go and reset.
 */
static int program_image(Bench *b, uint8_t *cur, const uint8_t *want, uint32_t size, int64_t after_each_ns)
{
    uint32_t st = 0, o, i, v = 0;
    int pages = 0, t;

    w32(b, DHCSR, 0xa05f0003);
    w32(b, DEMCR, 1);
    w32(b, AIRCR, 0x05fa0004);
    for (t = 0; t < 20; t++) {
        if (r32(b, DHCSR, &v) == 0 && (v & 0x20000)) {
            break;
        }
        w32(b, DHCSR, 0xa05f0003);
    }
    if (t == 20) {
        return -1;
    }
    w32(b, FMC_KEY, 0x45670123);
    w32(b, FMC_KEY, 0xcdef89ab);
    if (r32(b, FMC_CTL, &st) || (st & 0x80)) {
        return -2;
    }
    for (o = 0; o < size; o += 2048) {
        bool erase = false, bad = false;
        uint32_t next = 0xffffffff, x;

        if (!memcmp(cur + o, want + o, 2048)) {
            continue;
        }
        for (i = 0; i < 2048; i += 2) {
            if (memcmp(cur + o + i, want + o + i, 2) && (cur[o + i] != 0xff || cur[o + i + 1] != 0xff)) {
                erase = true;
            }
        }
        w32(b, FMC_STAT, 0x34);
        if (erase) {
            w32(b, FMC_CTL, 2);
            w32(b, FMC_ADDR, 0x08000000 + o);
            w32(b, FMC_CTL, 0x42);
            if (fmc_wait(b, &st) < 0 || (st & 0x14)) {
                return -3;
            }
            w32(b, FMC_CTL, 0);
            memset(cur + o, 0xff, 2048);
        }
        w32(b, FMC_CTL, 1);
        x = 0x23000011;
        sx(b, 1, 0, 0, &x);
        for (i = 0; i < 2048 && !bad; i += 2) {
            uint32_t a = 0x08000000 + o + i, d = (uint32_t)(want[o + i] | want[o + i + 1] << 8) << ((a & 2) * 8);

            if (!memcmp(cur + o + i, want + o + i, 2)) {
                continue;
            }
            x = a;
            if ((a != next || !(a & 0x3ff)) && sx(b, 1, 0, 4, &x) != 1) {
                bad = true;
            }
            if (!bad && sx(b, 1, 0, 0xc, &d) != 1) {
                bad = true;
            }
            next = a + 2;
            host_waits(b, after_each_ns);
        }
        x = 0x23000012;
        sx(b, 1, 0, 0, &x);
        if (fmc_wait(b, &st) < 0) {
            bad = true;
        }
        w32(b, FMC_CTL, 0);
        if (read_mem(b, 0x08000000 + o, cur + o, 2048) || bad || memcmp(cur + o, want + o, 2048)) {
            return -4;
        }
        pages++;
    }
    w32(b, FMC_CTL, 0x80);
    w32(b, DEMCR, 0);
    w32(b, DHCSR, 0xa05f0000);
    w32(b, AIRCR, 0x05fa0004);
    return pages;
}

static void bench_init(Bench *b, int64_t period, bool slowest)
{
    SwdTarget t = { .opaque = &b->chip, .mem_read = chip_read, .mem_write = chip_write };
    uint32_t i, x = 0x12345678;

    memset(b, 0, sizeof(*b));
    for (i = 0; i < FLASH_SIZE; i++) {
        x = x * 1664525 + 1013904223;
        b->chip.flash[i] = i < 0x60000 ? x >> 24 : 0xff;        /* a "program", then erased flash */
    }
    b->chip.fmc.flash = b->chip.flash;
    b->chip.fmc.size = FLASH_SIZE;
    b->chip.fmc.page = 0x800;
    b->chip.fmc.timed[1] = true;
    b->chip.fmc.zero_ok = true;
    b->chip.fmc.prog_ns = slowest ? GD32_FMC_PROG_MAX_NS : 0;
    gd32_fmc_reset(&b->chip.fmc);
    swd_dp_init(&b->dp, &t, 0x2ba01477, 0x24770011, 0xe00ff003, 0xfff);
    swd_wire_init(&b->wire, bench_xfer, b);
    b->period = period;
    b->io_out = true;
}

static void run(int64_t period)
{
    static Bench bench;
    static uint8_t got[FLASH_SIZE], want[FLASH_SIZE];
    Bench *b = &bench;
    uint32_t v = 0, x, st = 0, id = 0;
    int polls, i, r;

    printf("-- SWCLK period %lld ns\n", (long long)period);
    bench_init(b, period, false);

    /* before the JTAG-to-SWD sequence the port answers nothing */
    line_reset(b);
    CHECK(sx(b, 0, 1, 0, &v) == 7, "a request before the JTAG-to-SWD sequence gets no ACK (the pull-up: 7)");

    CHECK(port_open(b, &id) == 0, "the port opens");
    CHECK(id == 0x2ba01477, "DPIDR is 0x2BA01477, read %08x", id);
    CHECK(sx(b, 0, 1, 4, &v) == 1 && (v & 0xf0000000) == 0xf0000000, "CTRL/STAT: both power-ups asked for and acknowledged (%08x)", v);
    x = 0xf0;
    sx(b, 0, 0, 8, &x);                                 /* SELECT: the access port's last bank */
    CHECK(sx(b, 1, 1, 0xc, &v) == 1 && sx(b, 0, 1, 0xc, &v) == 1 && v == 0x24770011, "the access port's IDR is 0x24770011 (%08x)", v);
    CHECK(sx(b, 1, 1, 0x8, &v) == 1 && sx(b, 0, 1, 0xc, &v) == 1 && v == 0xe00ff003, "its BASE is 0xE00FF003 (%08x)", v);
    x = 0;
    sx(b, 0, 0, 8, &x);
    CHECK(sx(b, 1, 1, 0, &v) == 1 && sx(b, 0, 1, 0xc, &v) == 1 && v == 0x23000052, "CSW reads back with DeviceEn (%08x)", v);

    /* the flash's size, and 64 KiB of it */
    CHECK(r32(b, 0x1ffff7e0, &v) == 0 && (v & 0xffff) == 512, "the size word says 512 KiB (%08x)", v);
    CHECK(read_mem(b, 0x08000000, got, 65536) == 0 && !memcmp(got, b->chip.flash, 65536), "64 KiB of flash read over the port are the chip's");
    CHECK(read_mem(b, 0x08000000 + FLASH_SIZE - 4096, got, 4096) == 0 && !memcmp(got, b->chip.flash + FLASH_SIZE - 4096, 4096),
          "and its last 4 KiB");

    /* byte and half word accesses: the data in its byte lanes, the address counting by the size */
    x = 0x23000010;
    sx(b, 1, 0, 0, &x);                                 /* bytes */
    x = 0x08000001;
    sx(b, 1, 0, 4, &x);
    sx(b, 1, 1, 0xc, &v);
    sx(b, 1, 1, 0xc, &v);
    CHECK(v == (uint32_t)b->chip.flash[1] << 8, "a byte at an address ending in 1 comes in bits 15..8 (%08x)", v);
    sx(b, 0, 1, 0xc, &v);
    CHECK(v == (uint32_t)b->chip.flash[2] << 16, "the next one in bits 23..16 (%08x)", v);
    CHECK(sx(b, 1, 1, 4, &v) == 1 && sx(b, 0, 1, 0xc, &v) == 1 && v == 0x08000003, "TAR counted two bytes up (%08x)", v);
    x = 0x23000012;
    sx(b, 1, 0, 0, &x);
    /* memory: written and read back; TAR's count stays inside 4 KiB */
    CHECK(w32(b, 0x20000ffc, 0xcafe0001) == 0, "a word written to memory");
    x = 0xcafe0002;
    sx(b, 1, 0, 0xc, &x);                               /* the address has wrapped: 0x20000000 */
    CHECK(r32(b, 0x20000ffc, &v) == 0 && v == 0xcafe0001 && r32(b, 0x20000000, &v) == 0 && v == 0xcafe0002 &&
          r32(b, 0x20001000, &v) == 0 && v == 0, "the address's count wraps at 4 KiB");

    /* an address with nothing at it: a bus error, sticky; FAULT until ABORT clears it */
    x = 0x60000000;
    sx(b, 1, 0, 4, &x);
    CHECK(sx(b, 1, 1, 0xc, &v) == 1, "the read of a bad address is acknowledged (posted)");
    CHECK(sx(b, 0, 1, 0xc, &v) == 4, "the next request gets FAULT");
    CHECK(sx(b, 0, 1, 4, &v) == 1 && (v & 0x20), "CTRL/STAT can still be read and says STICKYERR (%08x)", v);
    CHECK(sx(b, 1, 0, 4, &x) == 4, "an access port write gets FAULT too");
    x = 0x1e;
    CHECK(sx(b, 0, 0, 0, &x) == 1 && sx(b, 0, 1, 4, &v) == 1 && !(v & 0xb2), "ABORT clears it (%08x)", v);
    CHECK(r32(b, 0x08000000, &v) == 0 && !memcmp(&v, b->chip.flash, 4), "and the port works again");

    /* a write whose data parity is wrong is not done: WDATAERR */
    x = 0x20000100;
    sx(b, 1, 0, 4, &x);
    x = 0x11111111;
    CHECK(sx_bad(b, 1, 0, 0xc, &x, BAD_DATA_PARITY) == 1, "a write with a wrong data parity is acknowledged (the ACK came first)");
    CHECK(sx(b, 0, 1, 4, &v) == 1 && (v & 0x80), "WDATAERR is set (%08x)", v);
    x = 0x1e;
    sx(b, 0, 0, 0, &x);
    CHECK(r32(b, 0x20000100, &v) == 0 && v == 0, "and nothing was written");

    /* a request with a wrong parity: no answer, and none until a line reset */
    CHECK(sx_bad(b, 0, 1, 0, &v, BAD_REQ_PARITY) == 7, "a request with a wrong parity gets no ACK");
    CHECK(sx(b, 0, 1, 0, &v) == 7, "nor does a right one after it");
    line_reset(b);
    CHECK(sx(b, 0, 1, 0, &v) == 1 && v == 0x2ba01477, "after a line reset DPIDR reads again");
    CHECK(sx(b, 0, 1, 4, &v) == 1 && (v & 0xf0000000) == 0xf0000000, "and the port's registers kept their values (%08x)", v);
    /* after a line reset anything but a read of DPIDR first: silence again */
    line_reset(b);
    CHECK(sx(b, 0, 1, 4, &v) == 7 && sx(b, 0, 1, 0, &v) == 7, "after a line reset a request other than DPIDR's read gets no ACK, nor what follows");
    line_reset(b);
    CHECK(sx(b, 0, 1, 0, &v) == 1, "until the next line reset");

    /* the core: halted at a reset */
    CHECK(r32(b, DHCSR, &v) == 0 && !(v & 0x20000), "the core runs (DHCSR %08x)", v);
    w32(b, DHCSR, 0xa05f0003);
    w32(b, DEMCR, 1);
    w32(b, AIRCR, 0x05fa0004);
    CHECK(r32(b, DHCSR, &v) == 0 && (v & 0x02020003) == 0x02020003, "after a reset with VC_CORERESET it is halted, S_RESET_ST set (%08x)", v);
    CHECK(r32(b, DHCSR, &v) == 0 && !(v & 0x02000000), "S_RESET_ST reads once");

    /* the flash controller */
    CHECK(r32(b, FMC_CTL, &v) == 0 && v == 0x80, "FMC_CTL is locked after the reset (%08x)", v);
    w32(b, FMC_CTL, 0x02);
    CHECK(r32(b, FMC_CTL, &v) == 0 && v == 0x80, "and takes nothing while locked");
    w32(b, FMC_KEY, 0x11111111);
    CHECK(sx(b, 0, 1, 4, &v) == 1 && (v & 0x20), "a wrong key ends in a bus error (STICKYERR)");
    x = 0x1e;
    sx(b, 0, 0, 0, &x);
    w32(b, FMC_KEY, 0x45670123);
    w32(b, FMC_KEY, 0xcdef89ab);
    CHECK(r32(b, FMC_CTL, &v) == 0 && v == 0, "the two keys unlock it (%08x)", v);

    /* a page erased: BUSY for 45 ms of the host's time, then ENDF */
    CHECK(b->chip.flash[0x1000] != 0xff || b->chip.flash[0x1001] != 0xff, "(the page holds something)");
    w32(b, FMC_STAT, 0x34);
    w32(b, FMC_CTL, 2);
    w32(b, FMC_ADDR, 0x08001234);
    {
        int64_t t0 = b->chip.now;

        w32(b, FMC_CTL, 0x42);
        CHECK(r32(b, FMC_STAT, &st) == 0 && (st & 1), "BUSY right after START (%08x)", st);
        CHECK(r32(b, FMC_CTL, &v) == 0 && (v & 0x42) == 0x42, "START reads 1 while it runs (%08x)", v);
        /* a second command and a write while it runs are dropped */
        w32(b, FMC_CTL, 0x42);
        polls = fmc_wait(b, &st);
        CHECK(polls > 0 && b->chip.now - t0 >= GD32_FMC_ERASE_NS && b->chip.now - t0 < GD32_FMC_ERASE_NS + 1000 * (period + 1000),
              "BUSY ends 45 ms after START (%lld ns, %d polls)", (long long)(b->chip.now - t0), polls);
        CHECK(st == 0x20, "then ENDF and no error (%08x)", st);
        CHECK(r32(b, FMC_CTL, &v) == 0 && v == 0x02, "START reads 0 again (%08x)", v);
        CHECK(b->chip.fmc.while_busy == 1, "the command that came while BUSY was dropped and counted (%u)", b->chip.fmc.while_busy);
    }
    CHECK(read_mem(b, 0x08001000, got, 2048) == 0, "the page reads");
    for (i = 0, r = 0; i < 2048; i++) {
        r += got[i] != 0xff;
    }
    CHECK(r == 0, "erased: all 0xff");
    CHECK(read_mem(b, 0x08000800, got, 2048) == 0 && !memcmp(got, b->chip.flash + 0x800, 2048) && got[5] != 0xff, "the page before it is untouched");
    w32(b, FMC_CTL, 0);

    /* half words programmed */
    w32(b, FMC_CTL, 1);
    x = 0x23000011;
    sx(b, 1, 0, 0, &x);
    x = 0x08001000;
    sx(b, 1, 0, 4, &x);
    x = 0x0000beef;
    sx(b, 1, 0, 0xc, &x);
    host_waits(b, 120000);
    x = 0xdead0000;                                     /* the address counted up by two: the upper lane */
    sx(b, 1, 0, 0xc, &x);
    x = 0x23000012;
    sx(b, 1, 0, 0, &x);
    polls = fmc_wait(b, &st);
    CHECK(polls > 0 && st == 0x20, "two half words programmed without an error (%08x)", st);
    CHECK(r32(b, 0x08001000, &v) == 0 && v == 0xdeadbeef, "and read back (%08x)", v);
    /* a half word over one that is not erased: PGERR, nothing written - unless zeros are written */
    w32(b, FMC_STAT, 0x34);
    CHECK(w32(b, 0x08001000, 0x12345678) == 0 && fmc_wait(b, &st) > 0 && (st & 4), "programming over what is not erased: PGERR (%08x)", st);
    CHECK(r32(b, 0x08001000, &v) == 0 && v == 0xdeadbeef, "and nothing changed");
    w32(b, FMC_STAT, 0x34);
    CHECK(w32(b, 0x08001000, 0) == 0 && fmc_wait(b, &st) > 0 && !(st & 4) && r32(b, 0x08001000, &v) == 0 && v == 0,
          "zeros may be programmed over anything (%08x, %08x)", st, v);
    /* a write while the one before is still BUSY is dropped */
    r = b->chip.fmc.while_busy;
    w32(b, 0x08001010, 0x11112222);
    if (period * 100 < GD32_FMC_PROG_NS) {
        w32(b, 0x08001014, 0x33334444);                 /* at once: the first has not finished */
        fmc_wait(b, &st);
        CHECK(b->chip.fmc.while_busy == r + 1 && r32(b, 0x08001014, &v) == 0 && v == 0xffffffff,
              "a word written 46 clocks after another, within its 47.5 us, is dropped (%08x)", v);
    } else {
        w32(b, 0x08001014, 0x33334444);                 /* a slow clock: the transaction itself took longer than the word */
        fmc_wait(b, &st);
        CHECK(b->chip.fmc.while_busy == r && r32(b, 0x08001014, &v) == 0 && v == 0x33334444, "with a slow clock each word has finished before the next (%08x)", v);
    }
    /* without PG a write to the flash does nothing but set WPERR */
    w32(b, FMC_CTL, 0);
    w32(b, FMC_STAT, 0x34);
    CHECK(w32(b, 0x08001020, 0x55555555) == 0 && r32(b, FMC_STAT, &st) == 0 && (st & 0x10) && r32(b, 0x08001020, &v) == 0 && v == 0xffffffff,
          "a write to the flash without PG: WPERR, nothing written (%08x)", st);
    /* locked again */
    w32(b, FMC_CTL, 0x80);
    CHECK(r32(b, FMC_CTL, &v) == 0 && v == 0x80, "LK locks it again");
    w32(b, DEMCR, 0);
    w32(b, DHCSR, 0xa05f0000);
    CHECK(r32(b, DHCSR, &v) == 0 && !(v & 0x20003), "the core let go (%08x)", v);

    /* a whole image, the way nocry-mcu writes one: every byte of 512 KiB different in a few pages, the loader's area too */
    CHECK(read_mem(b, 0x08000000, got, FLASH_SIZE) == 0 && !memcmp(got, b->chip.flash, FLASH_SIZE), "the whole flash read");
    memcpy(want, got, FLASH_SIZE);
    for (i = 0; i < 2048; i++) {
        want[i] ^= 0x5a;                                /* the first page (the loader's) */
        want[0x3000 + i] = i * 7;                       /* the program's first page */
        want[0x70000 + i] = i;                          /* a page that was erased: no erase needed */
    }
    want[0x7ffff] = 0;                                  /* the last byte */
    r = b->chip.resets;
    {
        int pages = program_image(b, got, want, FLASH_SIZE, 120000);

        CHECK(pages == 4, "four pages written (%d)", pages);
    }
    CHECK(!memcmp(b->chip.flash, want, FLASH_SIZE), "the chip holds the image");
    CHECK(b->chip.resets == r + 2 && !b->chip.halted && b->chip.fmc.locked, "the chip was reset twice, runs, and its controller is locked");
    CHECK(read_mem(b, 0x08000000, got, FLASH_SIZE) == 0 && !memcmp(got, want, FLASH_SIZE), "and reads back whole over the port");
    /* the same without the host's 120 us after each half word, as fast as the pins go */
    memcpy(want + 0x3000, b->chip.flash + 0x800, 2048);
    {
        int pages = program_image(b, got, want, FLASH_SIZE, 0);

        if (period * 46 >= GD32_FMC_PROG_NS) {
            CHECK(pages == 1, "a slow clock needs no wait between half words (%d)", pages);
        } else {
            CHECK(pages == -4, "a fast clock without a wait between half words: words are dropped, the page does not read back (%d)", pages);
        }
    }
    printf("   %llu clocks\n", (unsigned long long)b->clocks);
}

/*
 * The data sheet's longest times (215 us a word): a tool that gives each half word a fixed 120 us
 * loses every second one on a fast clock, and one that polls BUSY after each loses none.
 */
static void run_slowest(void)
{
    static Bench bench;
    static uint8_t got[FLASH_SIZE], want[FLASH_SIZE];
    Bench *b = &bench;
    uint32_t id = 0;
    int pages;

    printf("-- the longest flash times, SWCLK period 2 ns\n");
    bench_init(b, 2, true);
    CHECK(port_open(b, &id) == 0, "the port opens");
    memcpy(got, b->chip.flash, FLASH_SIZE);
    memcpy(want, got, FLASH_SIZE);
    memset(want + 0x70000, 0x33, 2048);
    pages = program_image(b, got, want, FLASH_SIZE, 120000);
    CHECK(pages == -4 && b->chip.fmc.while_busy > 0, "120 us after each half word is too short for a chip that takes 215: the page does not read back (%d, %u dropped)",
          pages, b->chip.fmc.while_busy);
    memcpy(want, got, FLASH_SIZE);
    memset(want + 0x70000, 0x44, 2048);
    pages = program_image(b, got, want, FLASH_SIZE, 215000);
    CHECK(pages == 1, "215 us after each is enough (%d)", pages);
}

int main(void)
{
    run(2);
    run(20000);
    run_slowest();
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
