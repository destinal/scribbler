/*
 * qidi-plus4: the Linux side of the QIDI Plus 4's main board - a Rockchip RK3328 (four
 * Cortex-A53) on Makerbase's "MKS Pi" design, running an Armbian image (Linux 5.16, the
 * mainline drivers).
 *
 * Started with -kernel/-initrd/-dtb: the image's own kernel, initial RAM disk and device tree
 * (the files its extlinux.conf names, on the image's first partition), with the image as the
 * eMMC.  There is no boot ROM, DDR blob, BL31 or U-Boot here: PSCI is answered by QEMU, and
 * what U-Boot does to the device tree on the board (the memory node, the command line, the
 * RAM disk's place) is done by QEMU's loader.
 *
 * What is modelled, at the RK3328's addresses (device tree: "Makerbase mks-pi", a changed
 * rk3328-roc-cc):
 *   4 x Cortex-A53, GIC-400 0xff811000, the generic timer (24 MHz)
 *   RAM from 0 (1 GiB); Linux is given it from 2 MiB
 *   UART0..2 (DesignWare 8250: 0xff110000, 0xff120000, 0xff130000) = ttyS0..2: the mainboard
 *   chip's line, the serial screen's, the tool head chip's - the second to fourth -serial (the
 *   first, the launcher's "console", has no port here: this Linux has no serial console)
 *   the eMMC on the DesignWare SD host 0xff520000 (-drive if=sd), and the SD card's host
 *   0xff500000 with no card in it (the host model is rk3562.c's)
 *   CRU 0xff440000 and the GRFs (0xff100000, 0xff450000, 0xff460000): registers written with a
 *   mask in the upper half, read back as written; the PLLs start as the loader leaves them
 *   and always read "locked"
 *   four GPIO banks (the first, DesignWare kind: 0xff210000..0xff240000) with interrupts
 *   I2C1 (rk3x, 0xff160000: rk3562.c's model) with the RK805 power chip at 0x18 (regulators
 *   and clock: its identity, every other register kept as written; its DEV_OFF switches the
 *   board off)
 *   USB: the high-speed and full-speed hosts side by side (EHCI 0xff5c0000, OHCI 0xff5d0000),
 *   which is where the launcher plugs a USB network adapter and USB sticks
 *   everything else between 0xff000000 and 4 GiB as registers that read back what was
 *   written; "-d unimp" lists every access to them.
 *
 * NOT modelled (their drivers find no device and give up): the Ethernet MAC (GMAC2PHY
 * 0xff550000) and its PHY, the OTG controller (dwc2 0xff580000) and the USB 3 controller
 * (dwc3 0xff600000), the display (VOP, HDMI), the GPU, video codecs, sound, the temperature
 * sensor (reads its lowest code), the SPI controller, PWM, the watchdog, the eFuse.
 *
 * GPL-2.0-or-later, as QEMU.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "system/address-spaces.h"
#include "system/blockdev.h"
#include "system/system.h"
#include "hw/core/boards.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/arm/boot.h"
#include "hw/arm/machines-qom.h"
#include "hw/char/serial-mm.h"
#include "hw/i2c/i2c.h"
#include "hw/intc/arm_gic.h"
#include "hw/sd/sd.h"
#include "hw/usb/hcd-ehci.h"
#include "hw/usb/hcd-ohci.h"
#include "target/arm/cpu.h"
#include "system/block-backend.h"
#include "system/reset.h"
#include "system/runstate.h"
#include "target/arm/gtimer.h"

#define R28_NCPU        4
#define R28_NSPI        128
#define R28_IO          0xff000000u
#define R28_IO_SIZE     0x01000000u     /* up to 4 GiB */
#define R28_GRF         0xff100000u
#define R28_CRU         0xff440000u
#define R28_USB2_GRF    0xff450000u
#define R28_USB3_GRF    0xff460000u
#define R28_I2C1        0xff160000u
#define R28_SDMMC       0xff500000u
#define R28_EMMC        0xff520000u
#define R28_EHCI        0xff5c0000u
#define R28_OHCI        0xff5d0000u
#define R28_GIC_DIST    0xff811000u
#define R28_GIC_CPU     0xff812000u
#define R28_GIC_HYP     0xff814000u
#define R28_GIC_VCPU    0xff816000u
#define R28_KERNEL_RAM  0x00200000u     /* what Linux is given starts here: below are the loader's and BL31's places */
#define R28_TIMER_HZ    23809523        /* the board's 24 MHz, in whole nanoseconds a tick (as h616.c) */

/* shared interrupts, as the device tree counts them */
#define R28_IRQ_SDMMC   12
#define R28_IRQ_EMMC    14
#define R28_IRQ_EHCI    16
#define R28_IRQ_OHCI    17
#define R28_IRQ_I2C1    37
#define R28_IRQ_GPIO0   51
#define R28_IRQ_UART0   55

static const hwaddr r28_uart[3] = { 0xff110000, 0xff120000, 0xff130000 };
static const hwaddr r28_gpio[4] = { 0xff210000, 0xff220000, 0xff230000, 0xff240000 };

/* the device types of rk3562.c used here (both files are in the same emulator) */
#define TYPE_RK_I2C     "rk3562-i2c"
#define TYPE_RK_DWMMC   "rk3562-dw-mshc"

/*
 * The PLLs (CON0 = feedback divider and first post divider, CON1 = reference divider, second
 * post divider, bit 10 "locked", bit 12 integer mode) and each one's bit in the mode register
 * (0x80) that chooses between it and the 24 MHz crystal.  As a loader leaves them: Linux
 * reckons every clock from what it reads here.
 */
static const struct { hwaddr con; uint16_t con0, con1; int shift; } r28_pll[] = {
    { 0x00,  84 | 2 << 12, 1 | 1 << 6 | 1 << 12, 0 },       /* APLL 1008 MHz */
    { 0x20, 100 | 3 << 12, 1 | 1 << 6 | 1 << 12, 4 },       /* DPLL 800 MHz */
    { 0x40, 100 | 2 << 12, 1 | 1 << 6 | 1 << 12, 8 },       /* CPLL 1200 MHz */
    { 0x60,  41 | 2 << 12, 1 | 1 << 6 | 1 << 12, 12 },      /* GPLL 492 MHz */
    { 0xa0,  99 | 4 << 12, 1 | 1 << 6 | 1 << 12, 1 },       /* NPLL 594 MHz */
};

/* ---- A GPIO bank (Rockchip's first version of the block: the DesignWare GPIO's port A) ---- */
#define TYPE_R28_GPIO "rk3328-gpio"
OBJECT_DECLARE_SIMPLE_TYPE(R28Gpio, R28_GPIO)

struct R28Gpio {
    SysBusDevice parent;
    MemoryRegion mmio;
    qemu_irq irq;
    qemu_irq out[32];
    uint32_t dr, ddr, inten, intmask, inttype, polarity, debounce;
    uint32_t raw;               /* edges seen and not yet acknowledged */
    uint32_t in;                /* the levels on the pins from outside */
    uint32_t in_reset;
};

static uint32_t r28_gpio_ext(R28Gpio *g)
{
    return (g->dr & g->ddr) | (g->in & ~g->ddr);
}

static uint32_t r28_gpio_pending(R28Gpio *g)
{
    uint32_t level = ~(r28_gpio_ext(g) ^ g->polarity) & ~g->inttype;    /* level kind: at its active level now */

    return (level | (g->raw & g->inttype)) & g->inten;
}

static void r28_gpio_update(R28Gpio *g)
{
    qemu_set_irq(g->irq, (r28_gpio_pending(g) & ~g->intmask) != 0);
}

/* the pins moved (from outside or by the registers): edge interrupts are remembered, outputs driven */
static void r28_gpio_edges(R28Gpio *g, uint32_t before)
{
    uint32_t now = r28_gpio_ext(g), changed = before ^ now;
    int i;

    g->raw |= changed & ~(now ^ g->polarity) & g->inttype & g->inten;
    for (i = 0; i < 32; i++) {
        if ((changed & g->ddr) >> i & 1) {
            qemu_set_irq(g->out[i], now >> i & 1);
        }
    }
    r28_gpio_update(g);
}

static void r28_gpio_set_in(void *opaque, int n, int level)
{
    R28Gpio *g = opaque;
    uint32_t before = r28_gpio_ext(g);

    g->in = deposit32(g->in, n, 1, level != 0);
    r28_gpio_edges(g, before);
}

static uint64_t r28_gpio_read(void *opaque, hwaddr addr, unsigned size)
{
    R28Gpio *g = opaque;

    switch (addr) {
    case 0x00: return g->dr;
    case 0x04: return g->ddr;
    case 0x30: return g->inten;
    case 0x34: return g->intmask;
    case 0x38: return g->inttype;
    case 0x3c: return g->polarity;
    case 0x40: return r28_gpio_pending(g) & ~g->intmask;
    case 0x44: return r28_gpio_pending(g);
    case 0x48: return g->debounce;
    case 0x50: return r28_gpio_ext(g);
    default: return 0;          /* (0x78, the second version's identity: none) */
    }
}

static void r28_gpio_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    R28Gpio *g = opaque;
    uint32_t before = r28_gpio_ext(g);

    switch (addr) {
    case 0x00: g->dr = value; break;
    case 0x04: g->ddr = value; break;
    case 0x30: g->inten = value; break;
    case 0x34: g->intmask = value; break;
    case 0x38: g->inttype = value; break;
    case 0x3c: g->polarity = value; break;
    case 0x48: g->debounce = value; break;
    case 0x4c: g->raw &= ~value; break;
    default: break;
    }
    r28_gpio_edges(g, before);
}

static const MemoryRegionOps r28_gpio_ops = {
    .read = r28_gpio_read,
    .write = r28_gpio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

static void r28_gpio_reset(DeviceState *dev)
{
    R28Gpio *g = R28_GPIO(dev);

    g->dr = g->ddr = g->inten = g->intmask = g->inttype = g->polarity = g->debounce = g->raw = 0;
    g->in = g->in_reset;
}

static void r28_gpio_get_in(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &R28_GPIO(obj)->in, errp);
}

/* all 32 pins' levels at once (QOM "in"): how a test or the launcher moves the inputs */
static void r28_gpio_put_in(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    R28Gpio *g = R28_GPIO(obj);
    uint32_t value, before = r28_gpio_ext(g);

    if (visit_type_uint32(v, name, &value, errp)) {
        g->in = value;
        r28_gpio_edges(g, before);
    }
}

static void r28_gpio_init(Object *obj)
{
    R28Gpio *g = R28_GPIO(obj);

    memory_region_init_io(&g->mmio, obj, &r28_gpio_ops, g, TYPE_R28_GPIO, 0x100);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &g->mmio);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &g->irq);
    qdev_init_gpio_in(DEVICE(obj), r28_gpio_set_in, 32);
    qdev_init_gpio_out(DEVICE(obj), g->out, 32);
    object_property_add(obj, "in", "uint32", r28_gpio_get_in, r28_gpio_put_in, NULL, NULL);
}

static const Property r28_gpio_properties[] = {
    DEFINE_PROP_UINT32("in-reset", R28Gpio, in_reset, 0),
};

static void r28_gpio_class_init(ObjectClass *oc, const void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(oc), r28_gpio_reset);
    device_class_set_props(DEVICE_CLASS(oc), r28_gpio_properties);
}

/*
 * ---- The power chip, a Rockchip RK805 on I2C1 at 0x18 ----
 * Regulators, a 32 kHz clock output, a clock and calendar.  Its identity (0x17, 0x18) is what
 * the kernel's rk808 driver asks first; every other register is kept as written.  Nothing is
 * switched: the board is always powered, and its interrupt line (GPIO2 A6, active low) stays
 * high - until DEV_OFF (bit 0 of DEV_CTRL, 0x4b) is written: the chip cuts the board's power.
 * Linux writes it as the last step of a power-off (the device tree makes the RK805 the
 * "system-power-controller": rk808's pm_power_off); without it the kernel's power-off returned
 * and it stopped in a panic ("Attempted to kill init").  A reboot does not write it (the board
 * restarts by PSCI or by the CRU's global reset, below; the driver's shutdown hook writes only
 * the sleep pin's function, 0x50).
 */
#define TYPE_RK805 "rk3328-rk805"
#define RK805_DEV_CTRL  0x4b
#define RK805_DEV_OFF   0x01
OBJECT_DECLARE_SIMPLE_TYPE(Rk805, RK805)

struct Rk805 {
    I2CSlave parent;
    uint8_t reg[256];
    uint8_t at;
    bool first;
};

static int rk805_event(I2CSlave *i2c, enum i2c_event event)
{
    if (event == I2C_START_SEND) {
        RK805(i2c)->first = true;
    }
    return 0;
}

static int rk805_send(I2CSlave *i2c, uint8_t data)
{
    Rk805 *p = RK805(i2c);

    if (p->first) {
        p->at = data;
        p->first = false;
    } else {
        if (p->at != 0x17 && p->at != 0x18) {
            p->reg[p->at] = data;
        }
        if (p->at == RK805_DEV_CTRL && (data & RK805_DEV_OFF)) {
            qemu_system_shutdown_request(SHUTDOWN_CAUSE_GUEST_SHUTDOWN);
        }
        p->at++;
    }
    return 0;
}

static uint8_t rk805_recv(I2CSlave *i2c)
{
    Rk805 *p = RK805(i2c);

    return p->reg[p->at++];
}

static void rk805_reset(DeviceState *dev)
{
    Rk805 *p = RK805(dev);

    memset(p->reg, 0, sizeof(p->reg));
    p->reg[0x17] = 0x80;        /* the chip's name: 805x */
    p->reg[0x18] = 0x50;
    p->reg[0x23] = 0x0f;        /* the four switching regulators on (DCDC_EN) */
    p->reg[0x27] = 0x07;        /* and the three linear ones (LDO_EN) */
}

static void rk805_class_init(ObjectClass *oc, const void *data)
{
    I2CSlaveClass *k = I2C_SLAVE_CLASS(oc);

    k->event = rk805_event;
    k->send = rk805_send;
    k->recv = rk805_recv;
    device_class_set_legacy_reset(DEVICE_CLASS(oc), rk805_reset);
}

/* ---- The machine ---- */
typedef struct R28State {
    MachineState parent;
    ARMCPU *cpu[R28_NCPU];
    DeviceState *gic;
    DeviceState *gpio[4];
    MemoryRegion io;
    uint32_t *soft;
} R28State;

#define TYPE_R28_MACHINE MACHINE_TYPE_NAME("qidi-plus4")
OBJECT_DECLARE_SIMPLE_TYPE(R28State, R28_MACHINE)

static struct arm_boot_info r28_binfo;

/* registers written with the bits to change named in the upper half */
static bool r28_hiword(hwaddr a)
{
    return (a >= R28_GRF && a < R28_GRF + 0x1000) || (a >= R28_CRU && a < R28_CRU + 0x1000) ||
           (a >= R28_USB2_GRF && a < R28_USB2_GRF + 0x10000) || (a >= R28_USB3_GRF && a < R28_USB3_GRF + 0x1000);
}

static uint64_t r28_soft_read(void *opaque, hwaddr addr, unsigned size)
{
    R28State *s = opaque;
    uint32_t v = s->soft[addr >> 2];
    hwaddr a = (addr & ~3) + R28_IO;
    int n;

    for (n = 0; n < ARRAY_SIZE(r28_pll); n++) {
        if (a == R28_CRU + r28_pll[n].con + 4) {
            v |= 1u << 10;              /* locked */
        }
    }
    for (n = 0; n < ARRAY_SIZE(r28_uart); n++) {
        if (a == r28_uart[n] + 0x7c) {
            v = 0x06;                   /* the UART's own status: room in the transmit queue, and it is empty */
        }
    }
    qemu_log_mask(LOG_UNIMP, "rk3328: read  %08" HWADDR_PRIx " = %08x\n", a, v);
    return v >> ((addr & 3) * 8);
}

static void r28_soft_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    R28State *s = opaque;
    hwaddr a = addr + R28_IO;

    qemu_log_mask(LOG_UNIMP, "rk3328: write %08" HWADDR_PRIx " = %08" PRIx64 "\n", a, value);
    if (size != 4) {
        return;
    }
    if (a == R28_CRU + 0x9c && value == 0xfdb9) {
        /* the "first global software reset": how Linux restarts the board without BL31 */
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        return;
    }
    if (r28_hiword(a)) {
        uint32_t mask = value >> 16;

        value = (s->soft[addr >> 2] & ~mask) | (value & mask);
    }
    s->soft[addr >> 2] = value;
}

static const MemoryRegionOps r28_soft_ops = {
    .read = r28_soft_read,
    .write = r28_soft_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

static void r28_reset(void *opaque)
{
    R28State *s = opaque;
    int n;

    memset(s->soft, 0, R28_IO_SIZE);
    for (n = 0; n < ARRAY_SIZE(r28_pll); n++) {
        s->soft[(R28_CRU + r28_pll[n].con - R28_IO) >> 2] = r28_pll[n].con0;
        s->soft[(R28_CRU + r28_pll[n].con + 4 - R28_IO) >> 2] = r28_pll[n].con1;
        s->soft[(R28_CRU + 0x80 - R28_IO) >> 2] |= 1u << r28_pll[n].shift;      /* the PLL, not the crystal */
    }
}

static void r28_init(MachineState *machine)
{
    R28State *s = R28_MACHINE(machine);
    MemoryRegion *sysmem = get_system_memory();
    DriveInfo *dinfo = drive_get(IF_SD, 0, 0);
    SysBusDevice *gicbus;
    DeviceState *i2c, *emmc;
    int i, ncpu = machine->smp.cpus;

    if (!machine->kernel_filename) {
        error_report("qidi-plus4: start it with -kernel, -initrd and -dtb (the Image, the RAM disk and the device "
                     "tree that the image's extlinux.conf names); the board's own loader, BL31 and U-Boot are not run");
        exit(1);
    }
    if (machine->ram_size > R28_IO) {
        error_report("qidi-plus4: at most %u MiB of memory", (unsigned)(R28_IO / MiB));
        exit(1);
    }
    memory_region_add_subregion(sysmem, 0, machine->ram);

    s->soft = g_malloc0(R28_IO_SIZE);
    memory_region_init_io(&s->io, OBJECT(machine), &r28_soft_ops, s, "rk3328.soft-registers", R28_IO_SIZE);
    memory_region_add_subregion_overlap(sysmem, R28_IO, &s->io, -1000);

    for (i = 0; i < ncpu; i++) {
        Object *cpu = object_new(machine->cpu_type);

        s->cpu[i] = ARM_CPU(cpu);
        object_property_set_int(cpu, "mp-affinity", i, &error_fatal);
        object_property_set_int(cpu, "cntfrq", R28_TIMER_HZ, &error_fatal);
        qdev_realize_and_unref(DEVICE(cpu), NULL, &error_fatal);
    }

    s->gic = qdev_new(TYPE_ARM_GIC);
    qdev_prop_set_uint32(s->gic, "num-irq", R28_NSPI + GIC_INTERNAL);
    qdev_prop_set_uint32(s->gic, "revision", 2);
    qdev_prop_set_uint32(s->gic, "num-cpu", ncpu);
    qdev_prop_set_bit(s->gic, "has-virtualization-extensions", true);
    /* (two worlds as on the chip; QEMU's loader hands the interrupts to the normal one: see h616.c) */
    qdev_prop_set_bit(s->gic, "has-security-extensions", true);
    gicbus = SYS_BUS_DEVICE(s->gic);
    sysbus_realize_and_unref(gicbus, &error_fatal);
    sysbus_mmio_map(gicbus, 0, R28_GIC_DIST);
    sysbus_mmio_map(gicbus, 1, R28_GIC_CPU);
    sysbus_mmio_map(gicbus, 2, R28_GIC_HYP);
    sysbus_mmio_map(gicbus, 3, R28_GIC_VCPU);
    for (i = 0; i < ncpu; i++) {
        DeviceState *cpu = DEVICE(s->cpu[i]);
        int ppi = R28_NSPI + i * GIC_INTERNAL + GIC_NR_SGIS;

        qdev_connect_gpio_out(cpu, GTIMER_PHYS, qdev_get_gpio_in(s->gic, ppi + 14));
        qdev_connect_gpio_out(cpu, GTIMER_VIRT, qdev_get_gpio_in(s->gic, ppi + 11));
        qdev_connect_gpio_out(cpu, GTIMER_HYP, qdev_get_gpio_in(s->gic, ppi + 10));
        qdev_connect_gpio_out(cpu, GTIMER_SEC, qdev_get_gpio_in(s->gic, ppi + 13));
        sysbus_connect_irq(gicbus, i, qdev_get_gpio_in(cpu, ARM_CPU_IRQ));
        sysbus_connect_irq(gicbus, i + ncpu, qdev_get_gpio_in(cpu, ARM_CPU_FIQ));
        sysbus_connect_irq(gicbus, i + 2 * ncpu, qdev_get_gpio_in(cpu, ARM_CPU_VIRQ));
        sysbus_connect_irq(gicbus, i + 3 * ncpu, qdev_get_gpio_in(cpu, ARM_CPU_VFIQ));
        sysbus_connect_irq(gicbus, i + 4 * ncpu, qdev_get_gpio_in(s->gic, ppi + 9));
    }

    /*
     * The launcher's first -serial is "the console": this board's Linux has none on a serial port
     * (the image's command line names no console, so the kernel's messages go to the HDMI screen
     * alone), and all three UARTs are taken.  It is left unconnected; the three after it are
     * ttyS0..2 (the chips' lines and the screen's: nothing sent is lost on any).
     */
    for (i = 0; i < ARRAY_SIZE(r28_uart); i++) {
        if (serial_hd(i + 1)) {
            serial_mm_set_lossless(serial_mm_init(sysmem, r28_uart[i], 2, qdev_get_gpio_in(s->gic, R28_IRQ_UART0 + i),
                                                  1500000, serial_hd(i + 1), DEVICE_LITTLE_ENDIAN), true);
        }
    }

    for (i = 0; i < ARRAY_SIZE(r28_gpio); i++) {
        s->gpio[i] = qdev_new(TYPE_R28_GPIO);
        if (i == 1) {
            /* the power chip's interrupt line (GPIO1 D0, active low) rests high */
            qdev_prop_set_uint32(s->gpio[i], "in-reset", 1u << 24);
        }
        object_property_add_child(OBJECT(machine), g_strdup_printf("gpio%d", i), OBJECT(s->gpio[i]));
        sysbus_realize_and_unref(SYS_BUS_DEVICE(s->gpio[i]), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(s->gpio[i]), 0, r28_gpio[i]);
        sysbus_connect_irq(SYS_BUS_DEVICE(s->gpio[i]), 0, qdev_get_gpio_in(s->gic, R28_IRQ_GPIO0 + i));
    }

    i2c = sysbus_create_simple(TYPE_RK_I2C, R28_I2C1, qdev_get_gpio_in(s->gic, R28_IRQ_I2C1));
    i2c_slave_create_simple(I2C_BUS(qdev_get_child_bus(i2c, "i2c")), TYPE_RK805, 0x18);

    /* the eMMC: "-drive if=sd,file=IMAGE,format=raw"; the SD card's host has no card */
    emmc = sysbus_create_simple(TYPE_RK_DWMMC, R28_EMMC, qdev_get_gpio_in(s->gic, R28_IRQ_EMMC));
    sysbus_create_simple(TYPE_RK_DWMMC, R28_SDMMC, qdev_get_gpio_in(s->gic, R28_IRQ_SDMMC));
    if (dinfo) {
        DeviceState *card = qdev_new(TYPE_EMMC);

        qdev_prop_set_drive_err(card, "drive", blk_by_legacy_dinfo(dinfo), &error_fatal);
        qdev_realize_and_unref(card, qdev_get_child_bus(emmc, "sd-bus"), &error_fatal);
    }

    /* USB: the high-speed and the full-speed host of the board's USB 2 sockets */
    sysbus_create_simple(TYPE_PLATFORM_EHCI, R28_EHCI, qdev_get_gpio_in(s->gic, R28_IRQ_EHCI));
    sysbus_create_simple(TYPE_SYSBUS_OHCI, R28_OHCI, qdev_get_gpio_in(s->gic, R28_IRQ_OHCI));

    r28_binfo.loader_start = R28_KERNEL_RAM;
    r28_binfo.ram_size = machine->ram_size - R28_KERNEL_RAM;
    r28_binfo.psci_conduit = QEMU_PSCI_CONDUIT_SMC;
    r28_binfo.board_id = -1;
    arm_load_kernel(s->cpu[0], machine, &r28_binfo);
    qemu_register_reset(r28_reset, s);
}

static void r28_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    static const char * const valid_cpu_types[] = { ARM_CPU_TYPE_NAME("cortex-a53"), NULL };

    mc->desc = "QIDI Plus 4 main board, the Linux side (Rockchip RK3328, Makerbase MKS Pi design)";
    mc->init = r28_init;
    mc->max_cpus = R28_NCPU;
    mc->default_cpus = R28_NCPU;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a53");
    mc->valid_cpu_types = valid_cpu_types;
    mc->minimum_page_bits = 12;         /* (see rk3562.c) */
    mc->default_ram_size = 1 * GiB;
    mc->default_ram_id = "rk3328.ram";
    mc->no_floppy = mc->no_cdrom = mc->no_parallel = 1;
}

static const TypeInfo r28_types[] = {
    {
        .name = TYPE_R28_MACHINE,
        .parent = TYPE_MACHINE,
        .instance_size = sizeof(R28State),
        .class_init = r28_machine_class_init,
        .interfaces = aarch64_machine_interfaces,
    }, {
        .name = TYPE_R28_GPIO,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(R28Gpio),
        .instance_init = r28_gpio_init,
        .class_init = r28_gpio_class_init,
    }, {
        .name = TYPE_RK805,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(Rk805),
        .class_init = rk805_class_init,
    },
};

DEFINE_TYPES(r28_types)
