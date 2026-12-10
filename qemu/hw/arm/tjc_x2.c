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
 *   0x10000000  16 MiB window onto the serial flash (read command set at 0x40001008, high address byte at 0x40001014)
 *   0x20000000  512 KiB SRAM
 *   0x40000000  system control (clocks, PLL, pin functions)       0x40001000  serial flash controller
 *   0x40006000  UART (host line, IRQ 20)                           0x40007000  timers (0x124: microseconds; ch 3: IRQ 54)
 *   0x40003000  SPI master (0x60 data, 0x64 status)                 0x40008000  watchdog
 *   0x4000a000  CRC unit
 *   0x40019000  LCD controller                                     0x40020000  DMA controller (IRQ 4)
 *   0x40024000  2D engine                                          0x40042000  second UART (IRQ 62)
 *   0xe0042000  cache controller
 * The panel's boot code (in the chip, not in the .tft) is stood in for: the firmware is taken from the .tft, its
 * words un-XORed with its length, and put at address 0, which is what the boot code leaves behind.
 */
#include "qemu/osdep.h"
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
#include "hw/arm/machines-qom.h"
#include "hw/misc/unimp.h"
#include "chardev/char-fe.h"
#include "system/address-spaces.h"
#include "system/system.h"
#include "target/arm/cpu.h"

#define TYPE_TJC_X2_MACHINE MACHINE_TYPE_NAME("tjc-x2")
OBJECT_DECLARE_SIMPLE_TYPE(TjcX2, TJC_X2_MACHINE)

#define TJC_NIRQ        112
#define TJC_CPU_HZ      200000000
#define TJC_IO_BASE     0x40000000
#define TJC_IO_SIZE     0x50000
#define TJC_SDRAM_SIZE  (8 * MiB)
#define TJC_XIP_BASE    0x10000000
#define TJC_XIP_SIZE    (16 * MiB)
#define TJC_RES_TABLE   0x20000          /* the .tft's resource table: 12 x {addr, len, type...}, addr from here */

#define R_SYS_CLKSEL    0x090
#define R_SYS_PLLSTAT   0x1a4
#define R_SYS_PINFLASH  0x2dc            /* bit 2: the first flash chip selected */
#define FL_BASE         0x1000
#define TIM_BASE        0x7000
#define TIM_US          0x7124           /* free-running microsecond counter */

typedef struct TjcUart {
    struct TjcX2 *m;
    uint32_t base;
    qemu_irq irq;
    CharFrontend chr;
    uint8_t fifo[256];
    unsigned head, count;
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
    char *tft, *model, *touch;
    uint8_t *flash;
    uint32_t flash_size;
    uint32_t regs[TJC_IO_SIZE / 4];
    uint8_t seen[TJC_IO_SIZE / 4];       /* bit 0: read logged, bit 1: write logged */
    uint32_t cache_regs[0x200 / 4];
    TjcUart uart[2];
    TjcTimer tim[8];
};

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

static int uart_can_receive(void *opaque)
{
    TjcUart *u = opaque;

    return sizeof(u->fifo) - u->count;
}

static void uart_receive(void *opaque, const uint8_t *buf, int size)
{
    TjcUart *u = opaque;

    for (int i = 0; i < size && u->count < sizeof(u->fifo); i++) {
        u->fifo[(u->head + u->count++) % sizeof(u->fifo)] = buf[i];
    }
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
            if (u->count) {
                *v = u->fifo[u->head];
                u->head = (u->head + 1) % sizeof(u->fifo);
                u->count--;
                qemu_chr_fe_accept_input(&u->chr);
            }
            uart_update(u);
            return true;
        case 0x14:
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

/* ---- the serial flash: window reads */

static uint32_t flash_cs_offset(TjcX2 *s)
{
    uint32_t bank = s->regs[(FL_BASE + 0x14) / 4];
    uint32_t off = (bank & 0x100) ? (bank & 0xff) << 24 : 0;

    return off;
}

static uint64_t xip_read(void *opaque, hwaddr addr, unsigned size)
{
    TjcX2 *s = opaque;
    uint64_t at = flash_cs_offset(s) + addr, v = 0;

    for (unsigned i = 0; i < size; i++) {
        v |= (uint64_t)(at + i < s->flash_size ? s->flash[at + i] : 0xff) << (8 * i);
    }
    return v;
}

static void xip_write(void *opaque, hwaddr addr, uint64_t v, unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR, "tjc: write to the flash window 0x%x\n", (unsigned)addr);
}

static const MemoryRegionOps xip_ops = {
    .read = xip_read,
    .write = xip_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/* ---- the peripheral space */

/* status bits the firmware waits on that the hardware sets at once here (what each waits for, from the code) */
static const struct { hwaddr off; uint32_t set; } done_bits[] = {
    { 0x0004, 0x40 },           /* system: memory controller started (after 0x40009058 bit 31) */
};

static uint64_t io_read(void *opaque, hwaddr off, unsigned size)
{
    TjcX2 *s = opaque;
    uint64_t v = 0;
    hwaddr w = off & ~3;

    if (uart_read(s, w, &v)) {
        return v >> (8 * (off & 3));
    }
    switch (w) {
    case TIM_US:
        v = (uint32_t)now_us();
        break;
    case R_SYS_PLLSTAT:
        v = s->regs[w / 4] | 0xff;          /* oscillators and PLLs ready */
        break;
    case R_SYS_CLKSEL:
        v = s->regs[w / 4] & ~0x100000;     /* clock switch done */
        break;
    default:
        v = s->regs[w / 4];
        for (int i = 0; i < ARRAY_SIZE(done_bits); i++) {
            if (done_bits[i].off == w) {
                v |= done_bits[i].set;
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

    if (size < 4) {
        uint32_t mask = (size == 1 ? 0xffu : 0xffffu) << (8 * (off & 3));

        v = (s->regs[w / 4] & ~mask) | ((v << (8 * (off & 3))) & mask);
    }
    if (uart_write(s, w, v)) {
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

/* ---- the stand-in for the boot code */

static void tjc_load(TjcX2 *s)
{
    gchar *raw;
    gsize len;
    GError *gerr = NULL;
    uint32_t fw_at, fw_len, key;
    uint8_t *fw;

    if (!s->tft) {
        error_report("tjc-x2: tft=FILE (the screen program) is needed");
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
    s->flash_size = MAX(len, 32 * MiB);
    s->flash = g_malloc(s->flash_size);
    memset(s->flash, 0xff, s->flash_size);
    memcpy(s->flash, raw, len);

    fw_at = TJC_RES_TABLE + ldl_le_p(raw + TJC_RES_TABLE + 12);
    fw_len = ldl_le_p(raw + TJC_RES_TABLE + 16);
    if (fw_len < 0x200 || fw_at + fw_len > len) {
        error_report("tjc-x2: no panel firmware in %s", s->tft);
        exit(1);
    }
    key = fw_len - 8;
    fw = g_malloc(fw_len);
    for (uint32_t i = 0; i + 4 <= fw_len; i += 4) {
        stl_le_p(fw + i, ldl_le_p(raw + fw_at + i) ^ key);
    }
    rom_add_blob_fixed("tjc-firmware", fw + 8, fw_len - 8, 0);
    g_free(fw);
    g_free(raw);
}

static void tjc_init(MachineState *machine)
{
    TjcX2 *s = TJC_X2_MACHINE(machine);
    MemoryRegion *sys = get_system_memory();
    DeviceState *armv7m;

    tjc_load(s);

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

    memory_region_init_io(&s->cache, NULL, &cache_ops, s, "tjc.cache", 0x1000);
    memory_region_add_subregion_overlap(&s->armv7m.container, 0xe0042000, &s->cache, 10);

    static const struct { uint32_t base; int irq; } uarts[2] = { { 0x6000, 20 }, { 0x42000, 62 } };
    for (int i = 0; i < 2; i++) {
        TjcUart *u = &s->uart[i];

        u->m = s;
        u->base = uarts[i].base;
        u->irq = qdev_get_gpio_in(armv7m, uarts[i].irq);
        qemu_chr_fe_init(&u->chr, serial_hd(i), &error_abort);
        qemu_chr_fe_set_handlers(&u->chr, uart_can_receive, uart_receive, NULL, NULL, u, NULL, true);
    }
    s->tim[3].ch = 3;
    s->tim[3].irq = qdev_get_gpio_in(armv7m, 54);
    s->tim[3].t = timer_new_ns(QEMU_CLOCK_VIRTUAL, tim_expired, &s->tim[3]);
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
    object_class_property_set_description(oc, "tft", "The screen program (.tft) as stored in the panel's flash");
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
