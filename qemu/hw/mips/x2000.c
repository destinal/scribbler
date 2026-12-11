/*
 * Creality boards with the Ingenic X2000E: Nebula Pad and K1 mainboards.
 *
 * The machine starts the way the chip does: its boot ROM (played here, the ROM itself is not
 * needed) reads the first-stage loader from the eMMC into the chip's boot memory and jumps to
 * it.  "-bios FILE" takes the loader from a file instead, like a start over USB.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qemu/datadir.h"
#include "hw/core/cpu.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/clock.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/core/loader.h"
#include "hw/char/serial-mm.h"
#include "hw/sd/sd.h"
#include "hw/i2c/designware_i2c.h"
#include "hw/i2c/bitbang_i2c.h"
#include "../misc/scribbler_swd.h"
#include "hw/net/npcm_gmac.h"
#include "hw/usb/hcd-dwc2.h"
#include "hw/usb/usb.h"
#include "net/net.h"
#include "system/address-spaces.h"
#include "system/block-backend.h"
#include "system/blockdev.h"
#include "system/reset.h"
#include "system/system.h"
#include "system/cpu-timers.h"
#include "hw/core/irq.h"
#include "exec/cputlb.h"
#include "x2000.h"
#include "x2000_uart_pins.h"
#include "../misc/scribbler_bcm43430.h"
#include "../misc/scribbler_chip_lines.h"

const X2000Layout x2000_layout = {
    .gpio = X2000_GPIO, .gpio_port = 0x100,
    .tcu = X2000_TCU, .efuse = 0x13540000,
    .nuart = 10, .ni2c = 6, .nmsc = 3, .irq_i2c0 = X2000_IRQ_I2C0,
    .uart_hz = 150000000,
    .ram_max = 256 * MiB,
};

#define SPL_EMMC_OFFSET 0x4400      /* where the boot ROM looks for the loader on the eMMC */
#define SPL_MAX         0x6000      /* 24 KiB: what the boot memory holds besides the ROM's own data */
#define SPL_LOAD        (X2000_BOOTRAM + 0x1000)
#define SPL_ENTRY       0xb2401800u /* behind the loader's 2 KiB header */
#define SPL_STACK       0xb2401000u

/* Plays the boot ROM.  False: nothing to start, the chip waits in USB boot mode. */
static bool x2000_load_spl(X2000State *s)
{
    MachineState *ms = MACHINE(s);
    g_autofree uint8_t *spl = g_malloc0(SPL_MAX);
    const uint32_t empty = 0;

    if (s->cpm[0xcc >> 2] == 0x42575302) {      /* software asked for USB boot mode */
        return false;
    }
    if (ms->firmware) {
        g_autofree char *path = qemu_find_file(QEMU_FILE_TYPE_BIOS, ms->firmware);
        gsize len;
        g_autofree char *data = NULL;

        if (!path || !g_file_get_contents(path, &data, &len, NULL)) {
            error_report("cannot read the loader '%s'", ms->firmware);
            exit(1);
        }
        memcpy(spl, data, MIN(len, SPL_MAX));
    } else if (!s->emmc || blk_pread(s->emmc, SPL_EMMC_OFFSET, SPL_MAX, spl, 0) < 0) {
        return false;
    }
    if (!memcmp(spl + 0x800, &empty, 4) || !memcmp(spl + 0x800, "\xff\xff\xff\xff", 4)) {
        return false;
    }
    address_space_write(&address_space_memory, SPL_LOAD, MEMTXATTRS_UNSPECIFIED, spl, SPL_MAX);
    return true;
}

/*
 * The UARTs reach the outside only while their pins are theirs (x2000_uart_pins.h): what a UART
 * sends before then goes nowhere, and what its far end sends is lost, as on the chip.  Each
 * change of a port's function registers looks again (x2000_soc.c, gpio_update).
 * SCRIBBLER_X2000_UART_PINS=1 says each change on the emulator's standard error.
 */
void x2000_uart_pins_update(X2000State *s)
{
    X2000PinRegs ports[X2000_NGPIO];
    uint32_t wired, changed;
    int n;

    if (!s->uart_pins) {
        return;
    }
    for (n = 0; n < X2000_NGPIO; n++) {
        ports[n] = (X2000PinRegs){ s->gpio[n].intr, s->gpio[n].mask, s->gpio[n].pat1, s->gpio[n].pat0 };
    }
    wired = x2000_uarts_wired(ports);
    changed = wired ^ s->uarts_wired;
    s->uarts_wired = wired;
    for (n = 0; n < X2000_NUART; n++) {
        if ((changed >> n & 1) && s->uart[n]) {
            serial_mm_set_wired(s->uart[n], wired >> n & 1);
            if (scribbler_getenv("X2000_UART_PINS")) {
                fprintf(stderr, "x2000: UART%d %s\n", n, wired >> n & 1 ? "has its pins" : "is off its pins");
            }
        }
    }
}

/* the console UART's pins at its usual place given to it, as a loader that printed there leaves them */
static void x2000_console_pins(X2000State *s)
{
    const X2000UartPlace *place;
    int i;

    if (!s->uart_pins || !x2000_uart_place(X2000_MACHINE_GET_CLASS(s)->console_uart, &place)) {
        return;
    }
    for (i = 0; i < 2; i++) {
        X2000Gpio *g = &s->gpio[place->pin[i] / 32];
        uint32_t bit = 1u << place->pin[i] % 32;

        g->intr &= ~bit;
        g->mask &= ~bit;
        g->pat1 = place->func & 2 ? g->pat1 | bit : g->pat1 & ~bit;
        g->pat0 = place->func & 1 ? g->pat0 | bit : g->pat0 & ~bit;
    }
    x2000_uart_pins_update(s);
}

/*
 * "-kernel FILE": a system of the user's own, started in place of the one on the eMMC.  FILE is a
 * legacy uImage that needs nothing passed to it (not compressed by U-Boot's reckoning: a kernel
 * that unpacks itself, with its device tree and, if it wants one, its RAM disk inside) - the form
 * nocryboot and Ingenic's loaders start.  The board's own loader does not run; what it would have
 * done to the chip before the jump is put here:
 *  - the clock unit as Creality's first-stage loader leaves it (x2000_loader_clocks[]: SEEN, the
 *    loader of a K1C's stock eMMC run in this emulator, 2026-12-09, its writes to the unit in
 *    their order; the kernel's clock driver reads the PLLs and dividers from there);
 *  - the kernel's arguments as that loader passes them: a0 = 2, a1 = { "", line }, and the line
 *    is -append's ("" unless given: the kernel's own, from its device tree, then stands alone);
 *  - the console's two pins given to its UART, as a loader that printed there leaves them
 *    (x2000_console_pins).
 * The eMMC, if the machine has one, is there for the system to use.
 */
#define UIMAGE_MAGIC    0x27051956
#define KERNEL_ARGV_AT  0x00008000      /* the argument strings: low memory, below any kernel */

static const struct { hwaddr reg; uint32_t val; } x2000_loader_clocks[] = {
    { 0x20, 0 }, { 0xec, 7 }, { 0x28, 0 }, { 0x24, 0 },
    { 0x00, 0x9a094410 },       /* CPCCR */
    { 0x10, 0x03100861 },       /* CPAPCR: the loader's console says 03100869 - with the "on" bit the unit adds */
    { 0x14, 0x07c04841 },       /* CPMPCR (07c04849) */
    { 0x18, 0x03101861 },       /* CPEPCR (03101869) */
    { 0x2c, 0xa0000002 },       /* DDRCDR */
    { 0x30, 0x680000fe }, { 0x4c, 0x680000fe }, { 0x50, 0x60000002 }, { 0x54, 0x680000fe }, { 0x58, 0x680000fe },
    { 0x5c, 0x680000fe }, { 0x60, 0x40000000 }, { 0x64, 0x680000fe }, { 0x68, 0x60200007 }, { 0x6c, 0x680000fe },
    { 0x74, 0x680000fe }, { 0x78, 0x680000fe }, { 0x7c, 0x40000000 }, { 0x84, 0x40000000 }, { 0x8c, 0x40000000 },
    { 0xa4, 0x40000000 }, { 0xa8, 0x40000000 }, { 0xdc, 0x680000fe },
};

static bool x2000_load_kernel(X2000State *s)
{
    MachineState *ms = MACHINE(s);
    CPUMIPSState *env = &s->cpu[0]->env;
    const char *line = ms->kernel_cmdline ? ms->kernel_cmdline : "";
    g_autofree char *img = NULL;
    uint32_t size, load, ep, argv[2], at = KERNEL_ARGV_AT;
    gsize len;
    int i;

    if (!g_file_get_contents(ms->kernel_filename, &img, &len, NULL)) {
        error_report("cannot read the kernel '%s'", ms->kernel_filename);
        exit(1);
    }
    if (len < 64 || ldl_be_p(img) != UIMAGE_MAGIC) {
        error_report("%s is not a uImage (a kernel image with U-Boot's 64-byte header)", ms->kernel_filename);
        exit(1);
    }
    size = ldl_be_p(img + 12);
    load = ldl_be_p(img + 16);
    ep = ldl_be_p(img + 20);
    if (img[31] != 0) {
        error_report("%s: a uImage for the loader to unpack (compression %u) is not supported; one that unpacks itself is",
                     ms->kernel_filename, (uint8_t)img[31]);
        exit(1);
    }
    if (size > len - 64 || (load & 0x1fffffff) + (uint64_t)size > MIN(ms->ram_size, 256 * MiB)) {
        error_report("%s: the uImage is cut short, or does not fit the board's memory at %#x", ms->kernel_filename, load);
        exit(1);
    }
    address_space_write(&address_space_memory, load & 0x1fffffff, MEMTXATTRS_UNSPECIFIED, img + 64, size);
    for (i = 0; i < ARRAY_SIZE(x2000_loader_clocks); i++) {
        s->cpm[x2000_loader_clocks[i].reg >> 2] = x2000_loader_clocks[i].val;
    }
    x2000_console_pins(s);

    /* argv[0] (empty), argv[1] (the whole line), then the vector */
    argv[0] = cpu_to_le32(0x80000000u | at);
    address_space_write(&address_space_memory, at, MEMTXATTRS_UNSPECIFIED, "", 1);
    at += 4;
    argv[1] = cpu_to_le32(0x80000000u | at);
    address_space_write(&address_space_memory, at, MEMTXATTRS_UNSPECIFIED, line, strlen(line) + 1);
    at = ROUND_UP(at + strlen(line) + 1, 4);
    address_space_write(&address_space_memory, at, MEMTXATTRS_UNSPECIFIED, argv, sizeof(argv));
    env->active_tc.gpr[4] = 2;
    env->active_tc.gpr[5] = (int32_t)(0x80000000u | at);
    env->active_tc.gpr[6] = 0;
    env->active_tc.gpr[7] = 0;
    env->CP0_Status &= ~(1 << CP0St_ERL);
    cpu_set_pc(CPU(s->cpu[0]), (int32_t)ep);
    info_report("x2000: -kernel: the uImage \"%.32s\" starts at %#x in place of the system on the eMMC", img + 32, ep);
    return true;
}

static void x2000_reset(void *opaque)
{
    X2000State *s = opaque;
    X2000MachineClass *xc = X2000_MACHINE_GET_CLASS(s);
    int n;

    x2000_soc_reset(s);
    x2000_uart_pins_update(s);                  /* every pin a GPIO input: no UART reaches its pins */
    for (n = 0; n < X2000_NCPU; n++) {
        CPUState *cs = CPU(s->cpu[n]);

        cpu_reset(cs);
        cs->halted = n > 0;                     /* the second core waits for the core control unit */
    }
    if (xc->boot) {
        s->usb_boot = !xc->boot(s);
        if (s->usb_boot) {
            CPU(s->cpu[0])->halted = 1;
            s->in_reset[0] = true;
        }
        return;
    }
    if (MACHINE(s)->kernel_filename) {
        s->usb_boot = false;
        x2000_load_kernel(s);
        return;
    }
    s->usb_boot = !x2000_load_spl(s);
    if (s->usb_boot) {
        warn_report("no boot loader to start: the board is in USB boot mode (not emulated yet)");
        CPU(s->cpu[0])->halted = 1;
        s->in_reset[0] = true;
    } else {
        cpu_set_pc(CPU(s->cpu[0]), (int32_t)SPL_ENTRY);
        s->cpu[0]->env.active_tc.gpr[29] = (int32_t)SPL_STACK;
    }
}

/*
 * The K1 family's controller chips' supply and the mainboard chip's reset line.  PB28 switches
 * the supply of the three chips (mainboard, nozzle, bed), PA07 is the mainboard chip's NRST
 * (active low; the device tree's `nrst-gpio` of the kernel's SWD programmer, node "swd").
 * Creality's /usr/bin/mcu_reset.sh (master-server's recovery after "Unable to connect", the
 * factory reset, the factory test) and the CFS-C firmware's check_fw.py (at every start of
 * klippy) pulse them with cmd_gpio: both low, a second, PB28 high, PA07 high.  Neither pin is
 * in a node that the kernel drives: as an input each rests where the chips run - PB28 on (the
 * chips have power at a cold start while nothing drives it: a pull to "on", inferred), PA07
 * high (the chip's own pull-up on NRST).  Which chips hang on PB28 is inferred too: after one
 * pulse check_fw.py expects all three loaders to answer, and only the mainboard chip has PA07.
 *
 * The levels - as outputs and as inputs - go to the chips' emulators through the file they
 * share (../misc/scribbler_chip_lines.h; gd32f303.c looks at it).  It is taken up when a line
 * first leaves its rest, so a board started by hand that never touches the pins leaves none.
 */
static void x2000_chip_lines(X2000State *s)
{
    X2000MachineClass *xc = X2000_MACHINE_GET_CLASS(s);
    int sup = xc->chip_supply_gpio, rst = xc->chip_nrst_gpio;
    bool off = !(s->gpio[sup / 32].level >> sup % 32 & 1);
    bool low = !(s->gpio[rst / 32].level >> rst % 32 & 1);
    ChipLines *l = s->chip_lines;

    if (!l) {
        if (!off && !low) {
            return;
        }
        l = s->chip_lines = cpu_clock_share_file(CHIP_LINES_FILE, sizeof(ChipLines));
        if (!l) {
            warn_report_once("k1: cannot share %s: the controller chips do not see their supply and reset line", CHIP_LINES_FILE);
            return;
        }
    }
    /* the level first, then the count: a chip reads the count first (scribbler_chip_lines.h) */
    if (off != s->chip_off) {
        qatomic_set(&l->supply_off, off);
        if (off) {
            qatomic_set(&l->supply_cycles, qatomic_read(&l->supply_cycles) + 1);
        }
        info_report("k1: the controller chips' supply is %s (PB28 %s)", off ? "off" : "on again", off ? "low" : "high");
        s->chip_off = off;
    }
    if (low != s->chip_low) {
        qatomic_set(&l->nrst_low, low);
        if (low) {
            qatomic_set(&l->pulses, qatomic_read(&l->pulses) + 1);
        }
        info_report("k1: the mainboard chip's reset line is %s (PA07 %s)", low ? "held low" : "let go", low ? "low" : "high");
        s->chip_low = low;
    }
}

static void x2000_chip_line(void *opaque, int n, int level)
{
    x2000_chip_lines(opaque);
}

/* the SoC's reset (a reboot): its pins are inputs again, the nets at rest - the chips' supply on, their reset let go */
static void x2000_chip_lines_reset(void *opaque)
{
    x2000_chip_lines(opaque);
}

static void x2000_chip_lines_init(X2000State *s)
{
    X2000MachineClass *xc = X2000_MACHINE_GET_CLASS(s);
    int pins[2] = { xc->chip_supply_gpio, xc->chip_nrst_gpio };
    qemu_irq *irq = qemu_allocate_irqs(x2000_chip_line, s, 2);
    int i;

    for (i = 0; i < 2; i++) {
        qemu_set_irq(s->gpio_in[pins[i]], 1);
        s->gpio[pins[i] / 32].watch |= 1u << pins[i] % 32;
        s->gpio_out[pins[i]] = irq[i];
    }
    qemu_register_reset(x2000_chip_lines_reset, s);
}

/*
 * The mainboard chip's debug port (SWD).  On the K1 family's boards the chip's SWCLK and SWDIO
 * are wired to PA06 and PA10 of this computer (the nocry project read a real K1 Max's chip
 * through them), and a system works them as plain pins.  The port itself is the chip's, in the
 * chip's emulator; here is the wire (../misc/scribbler_swd.h): each rising edge of SWCLK is
 * taken with what the system drives on SWDIO, and what the chip drives is the level PA10 reads.
 * Whole transactions go to the chip through the file the two emulators share, and the answer
 * is waited for: a quarter of a second at most, and a chip that did not answer is not asked
 * again for a second.  Let go by both sides SWDIO reads high: the chip's pin has a pull-up
 * from its reset [GD32F303 data sheet, pin definitions: PA13 JTMS/SWDIO].  Nothing here
 * depends on how fast the clock is.
 * swd=on: the chip's emulator serves the port (a chip that runs its program; a simulated one
 * has none, and the two pins are plain pins with nothing on them, as before).
 */
typedef struct X2000Swd {
    X2000State *s;
    SwdWire wire;
    SwdLink *link;
    int clk, io;
    bool clk_level, busy;
    uint32_t power_seen;
    int64_t dead_until;                     /* the chip did not answer: not asked again before (host's time, us) */
} X2000Swd;

static unsigned x2000_swd_xfer(void *opaque, unsigned op, uint32_t arg, uint32_t extra, uint32_t *data)
{
    X2000Swd *p = opaque;
    SwdLink *l = p->link;
    int64_t t = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), began = g_get_monotonic_time();
    uint32_t n;

    if (began < p->dead_until) {
        return SWD_ACK_NONE;
    }
    qatomic_set(&l->op, op);
    qatomic_set(&l->arg, arg);
    qatomic_set(&l->extra, extra);
    qatomic_set(&l->t_lo, (uint32_t)t);
    qatomic_set(&l->t_hi, (uint32_t)(t >> 32));
    n = qatomic_read(&l->asked) + 1;
    qatomic_set(&l->asked, n);
    while (qatomic_read(&l->done) != n) {
        int64_t waited = g_get_monotonic_time() - began;

        if (waited > 250000) {
            warn_report_once("k1: the mainboard chip's debug port does not answer (is the chip's emulator running?)");
            p->dead_until = g_get_monotonic_time() + 1000000;
            return SWD_ACK_NONE;
        }
        if (waited > 300) {
            g_usleep(50);
        }
    }
    *data = qatomic_read(&l->data);
    return qatomic_read(&l->ack);
}

void x2000_swd_pins_update(X2000State *s, int port)
{
    X2000Swd *p = s->swd_port;
    X2000Gpio *g = &s->gpio[port];
    uint32_t out = ~g->intr & g->mask & ~g->pat1;
    bool clk;

    if (p->busy || port != p->clk / 32) {
        return;
    }
    /* (the clock counts only while the system drives it) */
    clk = (out >> p->clk % 32 & 1) && (g->pat0 >> p->clk % 32 & 1);
    if (clk == p->clk_level) {
        return;
    }
    p->clk_level = clk;
    if (clk) {
        uint32_t power = qatomic_read(&p->link->power);
        bool up;

        if (power != p->power_seen) {
            p->power_seen = power;
            swd_wire_power_on(&p->wire);    /* the chip was without power: its port is as after power-on */
        }
        swd_wire_clock(&p->wire, out >> p->io % 32 & 1, g->pat0 >> p->io % 32 & 1);
        up = p->wire.drive ? p->wire.level : true;
        p->busy = true;
        qemu_set_irq(s->gpio_in[p->io], up);
        p->busy = false;
    }
}

static void x2000_swd_init(X2000State *s, int clk, int io)
{
    X2000Swd *p = g_new0(X2000Swd, 1);

    assert(clk / 32 == io / 32);
    p->link = cpu_clock_share_file(SWD_LINK_FILE, sizeof(SwdLink));
    if (!p->link) {
        warn_report("k1: cannot share %s: the mainboard chip's debug port is not connected", SWD_LINK_FILE);
        g_free(p);
        return;
    }
    p->s = s;
    p->clk = clk;
    p->io = io;
    p->power_seen = qatomic_read(&p->link->power);
    swd_wire_init(&p->wire, x2000_swd_xfer, p);
    qemu_set_irq(s->gpio_in[io], 1);
    s->swd_port = p;
}

/*
 * I2C4's two wires worked as plain pins.  The touch chip hangs on PC25 (clock) and PC26 (data).
 * The kernels give the pins to the I2C4 controller; a boot loader that wants to know whether
 * the screen is touched (nocryboot) has no driver for the controller and works the bus by hand:
 * the pins as open-drain GPIOs - driven low, or let go for the pull-up to raise.  So the same
 * devices answer on the pins: what the system drives goes to QEMU's bit-banged master
 * (hw/i2c/bitbang_i2c.c) on the controller's own bus, and the data wire's level - low while the
 * system or a device holds it - is what the pin reads.  Let go, both wires read high (the bus's
 * pull-ups: without them no I2C bus works).  While the pins belong to the controller nothing
 * drives them here and the bus is the controller's alone.
 */
typedef struct X2000I2cPins {
    bitbang_i2c_interface bb;
    int scl, sda;                           /* GPIO numbers */
    bool scl_up, sda_up;                    /* as the system leaves them: not driven low */
    bool busy;
} X2000I2cPins;

void x2000_i2c_pins_update(X2000State *s, int port)
{
    X2000I2cPins *p = s->i2c_pins;
    X2000Gpio *g = &s->gpio[port];
    uint32_t low = ~g->intr & g->mask & ~g->pat1 & ~g->pat0;     /* plain outputs at 0 */
    bool scl_up, sda_up;
    int wire = -1;

    if (p->busy || port != p->scl / 32) {
        return;
    }
    scl_up = !(low >> p->scl % 32 & 1);
    sda_up = !(low >> p->sda % 32 & 1);
    if (scl_up != p->scl_up) {
        p->scl_up = scl_up;
        wire = bitbang_i2c_set(&p->bb, BITBANG_I2C_SCL, scl_up);
    }
    if (sda_up != p->sda_up) {
        p->sda_up = sda_up;
        wire = bitbang_i2c_set(&p->bb, BITBANG_I2C_SDA, sda_up);
    }
    if (wire >= 0) {
        p->busy = true;
        qemu_set_irq(s->gpio_in[p->sda], wire);
        p->busy = false;
    }
}

static void x2000_i2c_pins_init(X2000State *s, I2CBus *bus, int scl, int sda)
{
    X2000I2cPins *p = g_new0(X2000I2cPins, 1);

    assert(scl / 32 == sda / 32);
    bitbang_i2c_init(&p->bb, bus);
    p->scl = scl;
    p->sda = sda;
    p->scl_up = p->sda_up = true;
    qemu_set_irq(s->gpio_in[scl], 1);
    qemu_set_irq(s->gpio_in[sda], 1);
    s->i2c_pins = p;
}

/*
 * The UARTs' IER, as the chip's bus would order the cores' writes.
 *
 * Ingenic's serial driver in the stock 4.4 kernels sends from its interrupt handler
 * (serial_ingenic_irq) without the port's lock, and keeps a copy of IER in memory.  Its
 * stop_tx, from the handler on one core, clears the transmit interrupt in the copy and then
 * writes the copy to IER; the serial core's start_tx, under the port's lock on the other
 * core, reads the copy and, if the bit is off, sets it there and in IER.  On the chip the
 * handler's two stores follow each other at once and its IER write is on the bus before the
 * other core can even see the new copy.  Here the IER write is a call into QEMU (behind its
 * big lock) that can come microseconds later, and the other core's whole start_tx fits in
 * between: its "on" reached IER first, the handler's older "off" last.  The copy then said
 * on, IER said off, start_tx never wrote IER again, and the UART sent only 32 bytes for each
 * interrupt it received - for good (seen on the K1's shell UART within minutes of steady
 * output, at host load 6-20; the driver's IRQ handler takes no lock in the K1 and KE
 * kernels, the Allwinner and mainline ones do).
 *
 * So the write that clears THRI and was made before another core's write that set it - the
 * other core's write came after this core's last access to the UART, which the handler
 * makes just before (LSR, THR) - is taken in the order it was made: before the other's, so
 * THRI stays on.  Nothing else of the write changes.  A driver with a lock never gives such
 * a pair.  For this one, an IER with THRI on while its copy says off costs one interrupt
 * that finds nothing to send (QEMU's THR interrupt is not raised again until THRE rises).
 * It is tied to this driver's pattern; SCRIBBLER_X2000_UART_AS_WRITTEN=1 in the emulator's
 * environment takes every write as it comes.  The repairs are counted on stderr (the
 * board's .err file), at most once in 10 s.
 */
typedef struct X2000Uart {
    MemoryRegion io;
    MemoryRegion *regs;                     /* the 16550's (serial-mm) */
    SerialState *serial;
    hwaddr base;
    uint64_t seq;                           /* accesses by the cores, counted */
    uint64_t last[X2000_NCPU];              /* each core's last access */
    uint64_t thri_seq;                      /* the last write that set THRI, */
    int thri_by;                            /* and by which core */
    uint64_t repairs;
    int64_t said;
    bool on;
} X2000Uart;

static void x2000_uart_access(X2000Uart *u, hwaddr addr, uint64_t *val, unsigned size, bool write)
{
    MemOp op = size_memop(size) | MO_LE;
    int c = current_cpu ? current_cpu->cpu_index : -1;

    if (u->on && c >= 0 && c < X2000_NCPU) {
        u->seq++;
        if (write && addr == 4 && !(u->serial->lcr & 0x80)) {
            uint8_t ier = u->serial->ier, v = *val;

            if (!(v & 2) && (ier & 2) && (v & 0xd) == (ier & 0xd) &&
                u->thri_by >= 0 && u->thri_by != c && u->thri_seq > u->last[c]) {
                int64_t now = get_clock_realtime();

                u->repairs++;
                if (now - u->said >= 10 * NANOSECONDS_PER_SECOND) {    /* told at most every 10 s */
                    fprintf(stderr, "x2000 uart %#" HWADDR_PRIx ": %" PRIu64 " IER writes clearing THRI taken before another"
                            " core's that set it (last: core %d's %#x before core %d's %#x)\n",
                            u->base, u->repairs, c, v, u->thri_by, ier);
                    u->said = now;
                }
                *val = v | 2;
            }
            if (*val & 2) {
                u->thri_by = c;
                u->thri_seq = u->seq;
            }
        }
        u->last[c] = u->seq;
    }
    if (write) {
        memory_region_dispatch_write(u->regs, addr, *val, op, MEMTXATTRS_UNSPECIFIED);
    } else {
        memory_region_dispatch_read(u->regs, addr, val, op, MEMTXATTRS_UNSPECIFIED);
    }
}

static uint64_t x2000_uart_read(void *opaque, hwaddr addr, unsigned size)
{
    uint64_t val = 0;

    x2000_uart_access(opaque, addr, &val, size, false);
    return val;
}

static void x2000_uart_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    x2000_uart_access(opaque, addr, &val, size, true);
}

static const MemoryRegionOps x2000_uart_ops = {
    .read = x2000_uart_read,
    .write = x2000_uart_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.max_access_size = 4,
    .impl.max_access_size = 4,
};

/* puts the UART's registers behind the front that orders IER (same place, same size) */
static void x2000_uart_ordered(MemoryRegion *sysmem, SerialMM *uart, hwaddr base)
{
    X2000Uart *u = g_new0(X2000Uart, 1);

    u->regs = sysbus_mmio_get_region(SYS_BUS_DEVICE(uart), 0);
    u->serial = &uart->serial;
    u->base = base;
    u->thri_by = -1;
    u->on = !scribbler_getenv("X2000_UART_AS_WRITTEN");
    u->said = INT64_MIN / 2;
    memory_region_del_subregion(sysmem, u->regs);
    memory_region_init_io(&u->io, OBJECT(uart), &x2000_uart_ops, u, "x2000.uart", memory_region_size(u->regs));
    u->io.disable_reentrancy_guard = true;  /* a front: the 16550's own region keeps the guard */
    memory_region_add_subregion(sysmem, base, &u->io);
}

void x2000_init(MachineState *ms)
{
    X2000State *s = X2000_MACHINE(ms);
    X2000MachineClass *xc = X2000_MACHINE_GET_CLASS(ms);
    MemoryRegion *sysmem = get_system_memory();
    DriveInfo *dinfo = drive_get(IF_SD, 0, 0);
    uint64_t low = MIN(ms->ram_size, 256 * MiB);
    int n, hd = 1;

    s->soc = xc->soc;
    /*
     * A device access in the middle of a translated block is done in place and the block runs
     * on (tcg_io_in_place, accel/tcg/cputlb.c), not given up and run again from the access as a
     * block of its own: none of these SoCs' devices changes the address space once the board
     * runs.  On the Nebula Pad (an Ender-3 V3 SE with SimpleAF and a CFS adapter: Linux takes
     * 8000 USB start-of-frame interrupts a second, each with device accesses) its emulator went
     * from 76-77 % of a host core to 68-73 % at idle, and from 98-99 % to 93-95 % printing.
     * SCRIBBLER_IO_IN_PLACE=0: as before.
     */
    tcg_io_in_place = g_strcmp0(scribbler_getenv("IO_IN_PLACE"), "0") != 0;
    if (ms->ram_size > s->soc->ram_max) {
        error_report("the chip takes at most %" PRIu64 " MiB of memory", s->soc->ram_max / MiB);
        exit(1);
    }
    s->cpuclk = clock_new(OBJECT(ms), "cpu-refclk");
    clock_set_hz(s->cpuclk, 1200000000);
    for (n = 0; n < X2000_NCPU; n++) {
        s->cpu[n] = mips_cpu_create_with_clock(ms->cpu_type, s->cpuclk, false);
        cpu_mips_irq_init_cpu(s->cpu[n]);
        cpu_mips_clock_init(s->cpu[n]);
    }

    /* the first 256 MiB at 0; on the X2600 the rest at 0x30000000 (its Linux: mem=256M@0x30000000) */
    if (ms->ram_size > low) {
        memory_region_init_alias(&s->ram_low, OBJECT(ms), "x2000.ram-low", ms->ram, 0, low);
        memory_region_add_subregion(sysmem, 0, &s->ram_low);
        memory_region_init_alias(&s->ram_high, OBJECT(ms), "x2000.ram-high", ms->ram, low, ms->ram_size - low);
        memory_region_add_subregion(sysmem, s->soc->ram_high, &s->ram_high);
    } else {
        memory_region_add_subregion(sysmem, 0, ms->ram);
    }
    memory_region_init_ram(&s->bootram, NULL, "x2000.bootram", 64 * KiB, &error_fatal);
    memory_region_add_subregion(sysmem, X2000_BOOTRAM, &s->bootram);
    memory_region_init_rom(&s->bootrom, NULL, "x2000.bootrom", 64 * KiB, &error_fatal);
    memory_region_add_subregion(sysmem, X2000_BOOTROM, &s->bootrom);

    x2000_soc_init(s, sysmem);

    /*
     * The board's console is the first serial port of the emulator, the other UARTs follow.
     * The X2000E's clock is 150 MHz: the divisor the kernel sets for 230400 baud must come out
     * as that, or QEMU paces the port as if it were hundreds of times slower (the X2600's
     * driver works from the 24 MHz crystal: x2600.c).
     */
    for (n = 0; n < s->soc->nuart; n++) {
        Chardev *chr = serial_hd(n == xc->console_uart ? 0 : hd++);
        SerialMM *uart = serial_mm_init(sysmem, X2000_UART + n * 0x1000, 2, s->irq[X2000_IRQ_UART0 - n],
                                        s->soc->uart_hz / 16, chr, DEVICE_LITTLE_ENDIAN);

        /* every UART but the console and the shell is a chip's line (or nothing): nothing sent is lost */
        serial_mm_set_lossless(uart, n != xc->console_uart && chr && strcmp(chr->label, "shell") != 0);
        if (fifo8_num_free(&uart->serial.xmit_fifo) < 64) {
            /*
             * The X2000E's transmit FIFO is 64 bytes, and Ingenic's driver writes 32 at a time
             * whenever it is half empty; QEMU's 16 lost the rest of each 32 while a terminal's
             * reader was a little slow (seen: 208 of 3000 lines of `seq` read at 3 KB/s).
             */
            fifo8_destroy(&uart->serial.xmit_fifo);
            fifo8_create(&uart->serial.xmit_fifo, 64);
        }
        x2000_uart_ordered(sysmem, uart, X2000_UART + n * 0x1000);
        s->uart[n] = uart;
        serial_mm_set_wired(uart, false);       /* (until its pins are its: x2000_uart_pins_update) */
    }
    /* the X2000E's UARTs and their pins (the X2600's places are other ones, not modelled: always on) */
    s->uart_pins = s->soc == &x2000_layout;
    if (!s->uart_pins) {
        for (n = 0; n < s->soc->nuart; n++) {
            serial_mm_set_wired(s->uart[n], true);
        }
    }

    /* MSC0: the eMMC.  MSC1: Wi-Fi (Creality's boards).  MSC2 has nothing connected. */
    for (n = 0; n < s->soc->nmsc; n++) {
        static const hwaddr base[3] = { X2000_MSC0, X2000_MSC1, X2000_MSC2 };
        static const int irq[3] = { X2000_IRQ_MSC0, X2000_IRQ_MSC1, X2000_IRQ_MSC2 };
        DeviceState *dev = qdev_new(TYPE_X2000_MSC);

        qdev_prop_set_uint8(dev, "sd-spec-version", 3);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, base[n]);
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, s->irq[irq[n]]);
        s->msc[n] = SYSBUS_SDHCI(dev);
    }
    if (dinfo) {
        DeviceState *card = qdev_new(TYPE_EMMC);

        s->emmc = blk_by_legacy_dinfo(dinfo);
        qdev_prop_set_drive_err(card, "drive", s->emmc, &error_fatal);
        qdev_realize_and_unref(card, qdev_get_child_bus(DEVICE(s->msc[0]), "sd-bus"), &error_fatal);
    }

    /*
     * six I2C controllers (Synopsys DesignWare); the X2600 has four.  Their FIFOs hold 64
     * entries (Ingenic's SDK: CONFIG_I2C_FIFO_LEN=64 for the X2000 and X2600 boards).
     */
    for (n = 0; n < s->soc->ni2c; n++) {
        DeviceState *dev = qdev_new(TYPE_DESIGNWARE_I2C);

        qdev_prop_set_uint32(dev, "fifo-depth", 64);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, X2000_I2C + n * 0x1000);
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, s->irq[s->soc->irq_i2c0 - n]);
        s->i2c[n] = I2C_BUS(qdev_get_child_bus(dev, "i2c-bus"));
    }
    if (xc->ns2009 || xc->gt9xx) {
        x2000_i2c_pins_init(s, s->i2c[4], 2 * 32 + 25, 2 * 32 + 26);       /* PC25, PC26 */
    }
    if (xc->spi_pins[0]) {
        x2000_spi_pins_init(s, xc->spi_pins[0], xc->spi_pins[1], xc->spi_pins[2], xc->spi_pins[3]);
    }
    if (xc->ns2009) {
        x2000_ns2009_init(s, s->i2c[4]);
        x2000_bl24c16_init(s, s->i2c[2]);       /* the printer's configuration memory, through the cable */
    }
    if (xc->gt9xx) {
        /* interrupt PA03, reset PA00, a 480 x 800 panel; its address until a system resets it: touch-addr */
        x2000_gt9xx_init(s, s->i2c[4], 0 * 32 + 3, 0 * 32 + 0, s->touch_addr == 0x14 ? 0x14 : 0x5d, 480, 800);
        x2000_bl24c16_init(s, s->i2c[2]);       /* the K1 has the configuration memory on its own board */
    }

    /*
     * Ethernet: the SoC's MAC is a Synopsys GMAC, and Creality's firmware loads the driver for it
     * on every board; where no PHY answers (a board without the socket) the driver gives up.
     * With the socket the network goes to it, and the Wi-Fi chip is left without one - unless
     * there is a second network for the chip (-nic ...,model=npcm-gmac and -nic ...,model=x2000-wifi,
     * or two -nic without a model: the first is the socket's), as on a K1 Max with both.
     */
    if (s->ethernet) {
        DeviceState *dev = qdev_new(TYPE_NPCM_GMAC);

        qemu_configure_nic_device(dev, true, NULL);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, X2000_GMAC0);
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, s->irq[X2000_IRQ_GMAC0]);
        x2000_eth_init(s, NPCM_GMAC(dev));      /* its PHY, a Realtek RTL8201F */
    }

    /*
     * USB: the SoC's one controller, a Synopsys DWC2 in OTG form (0x13500000, interrupt 1);
     * QEMU's model is a host-only core, and the kernel takes it as a host (its "otg" in the
     * device tree gives way to what the core says it can).  Only where asked for (QEMU's own usb=on,
     * or the CFS-C kit: cfs=FILE) - the older firmware lines were never run with a controller
     * there.  The kit's USB-to-CAN adapter is plugged into its one port (x2000_cfsc.c).
     * The X2600 has a second DWC2, host only (0x13540000, interrupt 2; the Creator 5's Wi-Fi
     * dongle is on it, not modelled); its boards' kernels always had both, so both are there.
     */
    /* (or the K1 CFS kit's CH340 cable, cfs-usb=ch341, with the boxes on the RS-485 line behind it: x2000_ch341.c) */
    bool ch341 = s->cfs_usb && !strcmp(s->cfs_usb, "ch341");

    if (machine_usb(ms) || s->cfs || ch341 || s->soc->usb_host) {
        DeviceState *dev = qdev_new(TYPE_DWC2_USB);

        object_property_add_const_link(OBJECT(dev), "dma-mr", OBJECT(sysmem));
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, X2000_OTG);
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, s->irq[X2000_IRQ_OTG]);
        /*
         * The board's hub in front of the port, always there (Creality's udev rules name the
         * devices 1-1.N): a high-speed one by default (scribbler-usb2-hub), as the board has;
         * usb-hub=usb1: QEMU's full-speed usb-hub instead, for a slow set-up; none: nothing
         * (QEMU then puts its usb-hub in front by itself once a second device comes).  Given
         * port 1, so that QEMU does not chain a hub of its own in front of it.
         */
        if (!s->usb_hub || strcmp(s->usb_hub, "none")) {
            bool usb1 = s->usb_hub && !strcmp(s->usb_hub, "usb1");
            USBDevice *hub = USB_DEVICE(qdev_new(usb1 ? "usb-hub" : "scribbler-usb2-hub"));

            if (s->usb_hub && !usb1 && strcmp(s->usb_hub, "usb2")) {
                error_report("usb-hub=%s: usb2, usb1 or none", s->usb_hub);
                exit(1);
            }
            qdev_prop_set_string(DEVICE(hub), "port", "1");
            qdev_prop_set_uint32(DEVICE(hub), "ports", s->usb_hub_ports ? s->usb_hub_ports : 7);
            object_property_add_child(OBJECT(ms), "board-hub", OBJECT(hub));
            usb_realize_and_unref(hub, &DWC2_USB(dev)->bus, &error_fatal);
        }
        if (ch341) {
            x2000_ch341_plug(OBJECT(ms), &DWC2_USB(dev)->bus, s->cfs, s->cfs_link, s->cfs_store, s->rs485_unit);
        } else if (s->cfs) {
            USBDevice *ad = USB_DEVICE(qdev_new("x2000-cfsc-adapter"));

            qdev_prop_set_string(DEVICE(ad), "cfs", s->cfs);
            qdev_prop_set_string(DEVICE(ad), "cfs-link", s->cfs_link ? s->cfs_link : "");
            qdev_prop_set_string(DEVICE(ad), "cfs-store", s->cfs_store ? s->cfs_store : "");
            object_property_add_child(OBJECT(ms), "cfsc", OBJECT(ad));
            usb_realize_and_unref(ad, &DWC2_USB(dev)->bus, &error_fatal);
        }
    }
    if (s->soc->usb_host) {
        DeviceState *dev = qdev_new(TYPE_DWC2_USB);

        object_property_add_const_link(OBJECT(dev), "dma-mr", OBJECT(sysmem));
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, s->soc->usb_host);
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, s->irq[s->soc->irq_usb_host]);
    }

    /* MSC1: the Wi-Fi chip (Creality's boards) */
    if (xc->sdio_wifi) {
        scribbler_bcm43430_init(qdev_get_child_bus(DEVICE(s->msc[1]), "sd-bus"),
                                &s->gpio_in[X2000_MACHINE_GET_CLASS(s)->wifi_wake_gpio], TYPE_X2000_WIFI, false);
        scribbler_bcm43430_card_irq(qemu_allocate_irq(x2000_msc_card_irq, s, 1));
    }

    qemu_register_reset(x2000_reset, s);
    if (xc->chip_supply_gpio && xc->chip_nrst_gpio) {
        x2000_chip_lines_init(s);           /* (after x2000_reset: its reset puts the pins at rest first) */
    }
    if (s->swd && xc->swd_clk_gpio) {
        x2000_swd_init(s, xc->swd_clk_gpio, xc->swd_io_gpio);
    }
}

static bool x2000_get_swd(Object *obj, Error **errp)
{
    return X2000_MACHINE(obj)->swd;
}

static void x2000_set_swd(Object *obj, bool value, Error **errp)
{
    X2000_MACHINE(obj)->swd = value;
}

static void x2000_get_rotate(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &X2000_MACHINE(obj)->rotate, errp);
}

static void x2000_set_rotate(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t deg;

    if (!visit_type_uint32(v, name, &deg, errp)) {
        return;
    }
    if (deg % 90 || deg > 270) {
        error_setg(errp, "rotate: 0, 90, 180 or 270");
        return;
    }
    X2000_MACHINE(obj)->rotate = deg;       /* the display takes it up at its next refresh */
}

/*
 * Fields of the machine set by -machine options.  (QEMU's object_class_property_add_uint32_ptr
 * takes the address of one value for the whole class, not an offset into each machine: given
 * offsetof(), setting the option wrote to that small number as an address and the emulator
 * crashed at start.)
 */
static void x2000_get_usb_hub_ports(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &X2000_MACHINE(obj)->usb_hub_ports, errp);
}

static void x2000_set_usb_hub_ports(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t n;

    if (!visit_type_uint32(v, name, &n, errp)) {
        return;
    }
    if (n > 15) {
        error_setg(errp, "usb-hub-ports: 1 to 15 (0: the default, 7)");
        return;
    }
    X2000_MACHINE(obj)->usb_hub_ports = n;
}

static void x2000_get_touch_addr(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t a = X2000_MACHINE(obj)->touch_addr == 0x14 ? 0x14 : 0x5d;

    visit_type_uint32(v, name, &a, errp);
}

static void x2000_set_touch_addr(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t a;

    if (!visit_type_uint32(v, name, &a, errp)) {
        return;
    }
    if (a != 0x5d && a != 0x14) {
        error_setg(errp, "touch-addr: 0x5d or 0x14");
        return;
    }
    X2000_MACHINE(obj)->touch_addr = a;
}

static bool x2000_get_eth_phy_wedge(Object *obj, Error **errp)
{
    return X2000_MACHINE(obj)->eth_phy_wedge;
}

static void x2000_set_eth_phy_wedge(Object *obj, bool value, Error **errp)
{
    X2000_MACHINE(obj)->eth_phy_wedge = value;
}

static bool x2000_get_ethernet(Object *obj, Error **errp)
{
    return X2000_MACHINE(obj)->ethernet;
}

static void x2000_set_ethernet(Object *obj, bool value, Error **errp)
{
    X2000_MACHINE(obj)->ethernet = value;
}

/*
 * Which of the board's networks are in use, as JSON: {"ethernet": true|false, "wifi": true|false}.
 * Ethernet: link and the MAC's receiver on; Wi-Fi: joined and past the key agreement.  The launcher
 * puts the printer's port forwards on the network in use, where it has both (network=both).
 */
static char *x2000_get_net_links(Object *obj, Error **errp)
{
    return g_strdup_printf("{\"ethernet\": %s, \"wifi\": %s}", x2000_eth_up(X2000_MACHINE(obj)) ? "true" : "false",
                           scribbler_bcm43430_up() ? "true" : "false");
}

#define X2000_STR_PROP(name, field) \
    static char *x2000_get_##field(Object *obj, Error **errp) \
    { \
        return g_strdup(X2000_MACHINE(obj)->field ? X2000_MACHINE(obj)->field : ""); \
    } \
    static void x2000_set_##field(Object *obj, const char *value, Error **errp) \
    { \
        g_free(X2000_MACHINE(obj)->field); \
        X2000_MACHINE(obj)->field = *value ? g_strdup(value) : NULL; \
    }
X2000_STR_PROP("cfs", cfs)
X2000_STR_PROP("cfs-link", cfs_link)
X2000_STR_PROP("cfs-store", cfs_store)
X2000_STR_PROP("cfs-usb", cfs_usb)
X2000_STR_PROP("usb-hub", usb_hub)
X2000_STR_PROP("rs485-unit", rs485_unit)
X2000_STR_PROP("eeprom", eeprom)
X2000_STR_PROP("eth-trace", eth_trace)
X2000_STR_PROP("eth-trace-pins", eth_trace_pins)
X2000_STR_PROP("eth-phy-reset", eth_phy_reset)
X2000_STR_PROP("eth-phy-power", eth_phy_power)

static void x2000_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    object_class_property_add_str(oc, "cfs", x2000_get_cfs, x2000_set_cfs);
    object_class_property_set_description(oc, "cfs",
        "The CFS-C kit plugged in: its USB-to-CAN adapter, box and cutter module; FILE describes the box");
    object_class_property_add_str(oc, "cfs-link", x2000_get_cfs_link, x2000_set_cfs_link);
    object_class_property_set_description(oc, "cfs-link", "File shared with the controller chips' emulators (filament, extruder)");
    object_class_property_add_str(oc, "cfs-store", x2000_get_cfs_store, x2000_set_cfs_store);
    object_class_property_set_description(oc, "cfs-store", "File that keeps how the box was left");
    object_class_property_add_str(oc, "cfs-usb", x2000_get_cfs_usb, x2000_set_cfs_usb);
    object_class_property_set_description(oc, "cfs-usb",
        "ch341: the K1 CFS kit's CH340 USB cable with an RS-485 line of filament boxes (cfs=FILE describes them) instead of the CFS-C kit");
    object_class_property_add_str(oc, "usb-hub", x2000_get_usb_hub, x2000_set_usb_hub);
    object_class_property_set_description(oc, "usb-hub",
        "The hub in front of the USB port: usb2 (a high-speed hub, as on the board; the default), usb1 (QEMU's full-speed hub), none");
    object_class_property_add(oc, "usb-hub-ports", "uint32", x2000_get_usb_hub_ports, x2000_set_usb_hub_ports, NULL, NULL);
    object_class_property_set_description(oc, "usb-hub-ports", "The ports of that hub (default 7)");
    object_class_property_add_str(oc, "rs485-unit", x2000_get_rs485_unit, x2000_set_rs485_unit);
    object_class_property_set_description(oc, "rs485-unit", "With cfs-usb=ch341: character devices (ID:ID...) that are the line to units in emulators of their own");
    object_class_property_add_str(oc, "eeprom", x2000_get_eeprom, x2000_set_eeprom);
    object_class_property_set_description(oc, "eeprom",
        "File that keeps the configuration memory (the BL24C16 on I2C2) between starts: written at each write of the system's");

    object_class_property_add_bool(oc, "ethernet", x2000_get_ethernet, x2000_set_ethernet);
    object_class_property_set_description(oc, "ethernet",
        "The board has an Ethernet socket (K1 Max): the network is on it instead of on the Wi-Fi chip "
        "(a second -nic, or one with model=x2000-wifi, is the Wi-Fi chip's)");
    object_class_property_add_str(oc, "eth-trace", x2000_get_eth_trace, x2000_set_eth_trace);
    object_class_property_set_description(oc, "eth-trace",
        "With ethernet=on: a file to record, with the virtual time, pin function and level changes, clock gates, "
        "MDIO and the PHY's resets and link (also $SCRIBBLER_ETH_TRACE; likewise SCRIBBLER_ETH_TRACE_PINS, SCRIBBLER_ETH_PHY_POWER)");
    object_class_property_add_str(oc, "eth-trace-pins", x2000_get_eth_trace_pins, x2000_set_eth_trace_pins);
    object_class_property_set_description(oc, "eth-trace-pins",
        "The pins whose changes the trace records: all (default), ports (PC) or pins (PB28), comma-separated");
    object_class_property_add_str(oc, "eth-phy-reset", x2000_get_eth_phy_reset, x2000_set_eth_phy_reset);
    object_class_property_set_description(oc, "eth-phy-reset", "The pin wired to the PHY's reset, active low (default PC05)");
    object_class_property_add_str(oc, "eth-phy-power", x2000_get_eth_phy_power, x2000_set_eth_phy_power);
    object_class_property_set_description(oc, "eth-phy-power",
        "A what-if for tests: the PHY's supply follows this output pin (high: on); no board is known to be wired so");
    object_class_property_add_bool(oc, "eth-phy-wedge", x2000_get_eth_phy_wedge, x2000_set_eth_phy_wedge);
    object_class_property_set_description(oc, "eth-phy-wedge",
        "A what-if for tests, with eth-phy-power: a supply that comes back while the PHY's reset line is high leaves "
        "its MDIO reading 0 until the reset line is pulsed (the K1 Max's Ethernet on the CFS-C firmware)");

    object_class_property_add_str(oc, "net-links", x2000_get_net_links, NULL);
    object_class_property_set_description(oc, "net-links",
        "Read only: which networks are in use, as JSON (ethernet: link and receiver on; wifi: joined)");

    object_class_property_add_bool(oc, "swd", x2000_get_swd, x2000_set_swd);
    object_class_property_set_description(oc, "swd", "The K1 family: the mainboard chip's debug port (SWD) on PA06 and PA10 is "
                                          "served by the chip's emulator (its machine has the same option): docs/swd.md");
    object_class_property_add(oc, "touch-addr", "uint32", x2000_get_touch_addr, x2000_set_touch_addr, NULL, NULL);
    object_class_property_set_description(oc, "touch-addr",
        "The K1's touch chip's bus address from power-on until a system resets the chip: 0x5d (default) or 0x14. "
        "The chip takes it from its interrupt pin's level at the end of a reset; what that level is on the board at "
        "power-on, with nothing driving it, is not known (taken as low: 0x5d). Creality's system resets it to 0x14");
    object_class_property_add(oc, "rotate", "uint32", x2000_get_rotate, x2000_set_rotate, NULL, NULL);
    object_class_property_set_description(oc, "rotate",
        "Show the picture turned clockwise by 0, 90, 180 or 270 degrees (for a panel mounted on its side)");

    mc->init = x2000_init;
    X2000_MACHINE_CLASS(oc)->soc = &x2000_layout;
    mc->block_default_type = IF_SD;
    mc->default_ram_size = 256 * MiB;
    mc->default_ram_id = "x2000.ram";
    mc->default_cpus = mc->min_cpus = mc->max_cpus = X2000_NCPU;
    mc->default_cpu_type = MIPS_CPU_TYPE_NAME("XBurst2");
    mc->no_floppy = mc->no_cdrom = mc->no_parallel = 1;
}

static void nebula_class_init(ObjectClass *oc, const void *data)
{
    MACHINE_CLASS(oc)->desc = "Creality Nebula Pad (Ingenic X2000E)";
    X2000_MACHINE_CLASS(oc)->console_uart = 4;
    X2000_MACHINE_CLASS(oc)->ns2009 = true;
    X2000_MACHINE_CLASS(oc)->wifi_wake_gpio = 4 * 32 + 2;      /* PE2 (130 in the device tree) */
    X2000_MACHINE_CLASS(oc)->buzzer_gpio = 2 * 32 + 3;         /* PC03: what /usr/bin/beep switches */
    X2000_MACHINE_CLASS(oc)->sdio_wifi = true;
    /* the accelerometer's spi-gpio bus (spidev2.0): SCK PE16, MOSI PE17, MISO PE18, select PE21 */
    X2000_MACHINE_CLASS(oc)->spi_pins[0] = 4 * 32 + 16;
    X2000_MACHINE_CLASS(oc)->spi_pins[1] = 4 * 32 + 17;
    X2000_MACHINE_CLASS(oc)->spi_pins[2] = 4 * 32 + 18;
    X2000_MACHINE_CLASS(oc)->spi_pins[3] = 4 * 32 + 21;
}

static void k1_class_init(ObjectClass *oc, const void *data)
{
    MACHINE_CLASS(oc)->desc = "Creality K1 mainboard (Ingenic X2000E)";
    X2000_MACHINE_CLASS(oc)->console_uart = 2;
    X2000_MACHINE_CLASS(oc)->gt9xx = true;
    X2000_MACHINE_CLASS(oc)->rotate = 270;      /* a 480 x 800 panel on its side */
    X2000_MACHINE_CLASS(oc)->wifi_wake_gpio = 3 * 32 + 5;      /* PD5 (101 in the K1's device tree) */
    X2000_MACHINE_CLASS(oc)->sdio_wifi = true;
    X2000_MACHINE_CLASS(oc)->swd_clk_gpio = 0 * 32 + 6;        /* PA06: the mainboard chip's SWCLK */
    X2000_MACHINE_CLASS(oc)->swd_io_gpio = 0 * 32 + 10;        /* PA10: its SWDIO */
    X2000_MACHINE_CLASS(oc)->chip_supply_gpio = 1 * 32 + 28;   /* PB28: mcu_reset.sh's PWR_PIN */
    X2000_MACHINE_CLASS(oc)->chip_nrst_gpio = 0 * 32 + 7;      /* PA07: its RESET_PIN */
}

static void x2000_instance_init(Object *obj)
{
    X2000_MACHINE(obj)->rotate = X2000_MACHINE_GET_CLASS(obj)->rotate;
}

static const TypeInfo x2000_types[] = {
    {
        .name = TYPE_X2000_MACHINE,
        .parent = TYPE_MACHINE,
        .abstract = true,
        .instance_size = sizeof(X2000State),
        .instance_init = x2000_instance_init,
        .class_size = sizeof(X2000MachineClass),
        .class_init = x2000_machine_class_init,
    }, {
        .name = MACHINE_TYPE_NAME("nebula"),
        .parent = TYPE_X2000_MACHINE,
        .class_init = nebula_class_init,
    }, {
        .name = MACHINE_TYPE_NAME("k1"),
        .parent = TYPE_X2000_MACHINE,
        .class_init = k1_class_init,
    },
};

DEFINE_TYPES(x2000_types)
