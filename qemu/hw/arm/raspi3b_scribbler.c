/*
 * raspi3b-scribbler: the Raspberry Pi 3 Model B as a Klipper printer's computer (job rpi3b).
 *
 * QEMU's raspi3b (BCM2837: four Cortex-A53, 1 GiB, its peripherals) with what that machine leaves
 * to the VideoCore firmware and to the board around the chip:
 *
 *   - The firmware's part of the start (raspi_firmware.c.inc).  The launcher reads config.txt and
 *     cmdline.txt from the card at every start (host/core/src/rpiboot.rs), takes the kernel, its
 *     RAM disk, the board's device tree and the overlays config.txt names out of the card's boot
 *     partition, and writes the plan this machine follows (boot-plan=FILE, lines of "key value"):
 *         base FILE                 the board's device tree (bcm2710-rpi-3-b.dtb)
 *         param NAME=VALUE          a parameter of the base tree (dtparam=)
 *         overlay FILE              an overlay (dtoverlay=), merged in the order given ...
 *         oparam NAME=VALUE         ... with its parameters
 *         serial 0x...              the board's serial number
 *         mac b8:27:eb:..:..:..     the Ethernet chip's address
 *         revision 0xa02082         the board's revision code
 *         model TEXT                /model
 *         gpu_mem N                 MiB the VideoCore keeps (gpu_mem=): the ARM gets the rest
 *     FILEs are relative to the plan's folder.  Without a plan the base tree is -dtb's, as is.
 *   - The ARM's generic timer at 19.2 MHz (the crystal the firmware programs CNTFRQ with; QEMU's
 *     default for an A53 is 62.5 MHz).
 *   - The mini UART's baud clock: the VPU clock of the clock manager (bcm2835_aux.c, patched).
 *   - The LAN9514 on the board: a USB 2.0 hub (0424:9514, five ports) in the SoC's one USB port
 *     (hcd-dwc2), its first port the Ethernet chip (scribbler-smsc95xx, 0424:ec00: "-nic
 *     ...,model=lan9514"; no -nic: the chip with no cable), ports 2-5 the board's four USB-A
 *     sockets (bus "usb-bus.0", ports "1.2" ... "1.5": chips' USB cables go there).
 *   - An ADXL345 on the 40-pin header's SPI0, its select on CE0 (GPIO8), where the printer's
 *     description has one there ("cs": "host:gpio8"; accel-desc=printer.json, world=FILE: the
 *     printer's World, which the chips' emulators share): printer_boards.c's accelerometer, made by
 *     host_accel.c.inc.  Linux's spi-bcm2835 drives CE0 as a GPIO (cs-gpios in the board's tree).
 *
 * Not modelled here: the 40-pin header's UART routing by GPIO14/15's function (the PL011 is the
 * first -serial, the mini UART the second, as in raspi3b), GPIO inputs and their interrupts, the
 * Wi-Fi/Bluetooth chip (its SDIO slot is empty), HDMI (vc4/v3d), sound.
 *
 * GPL-2.0-or-later, as QEMU.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/cutils.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/arm/boot.h"
#include "hw/arm/bcm2836.h"
#include "hw/arm/raspi_platform.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/qdev-properties.h"
#include "hw/usb/usb.h"
#include "hw/ssi/ssi.h"
#include "target/arm/cpu-qom.h"
#include "net/net.h"
#include "qom/object.h"
#include <libfdt.h>

#include "raspi_firmware.c.inc"

#define PI3B_BOARD_REV      0xa02082    /* Pi 3 Model B rev 1.2, 1 GB, Sony UK */
#define PI3B_TIMER_HZ       19200000
#define PI3B_GPU_MEM_MIB    64          /* the firmware's default on a 1 GB board */
#define PI3B_DTB_ROOM       (256 * KiB) /* room for what QEMU adds after the plan (memory, chosen) */

#define PI3B_ACCEL_CS_GPIO  8           /* SPI0's CE0 */

/* printer_boards.c (host_accel.c.inc) */
void *pb_host_accel_new(const char *desc_path, const char *world_path, int gpio);
void pb_host_accel_select(void *h, bool selected);
uint8_t pb_host_accel_byte(void *h, uint8_t out);

#define TYPE_PI3B_MACHINE MACHINE_TYPE_NAME("raspi3b-scribbler")
OBJECT_DECLARE_SIMPLE_TYPE(Pi3bState, PI3B_MACHINE)

typedef struct Pi3bParam {
    char *name, *value;
} Pi3bParam;

typedef struct Pi3bOverlay {
    char *file;
    GArray *params;                 /* Pi3bParam */
} Pi3bOverlay;

struct Pi3bState {
    RaspiBaseMachineState parent_obj;
    BCM283XState soc;
    char *firmware;                 /* the plan's file */
    /* the plan */
    char *base;
    GArray *params;                 /* Pi3bParam: the base tree's */
    GArray *overlays;               /* Pi3bOverlay */
    uint64_t serial;
    uint8_t mac[6];
    bool has_mac;
    uint32_t revision;
    char *model;
    uint32_t gpu_mem;
    /* an accelerometer on SPI0 (CE0), where the printer's description has one there */
    char *accel_desc, *world;
};

/* ---- a device on SPI0 with its select on a GPIO: the accelerometer (host_accel.c.inc) ---- */
#define TYPE_PI3B_SPI_ACCEL "scribbler-pi3b-spi-accel"
OBJECT_DECLARE_SIMPLE_TYPE(Pi3bSpiAccel, PI3B_SPI_ACCEL)

struct Pi3bSpiAccel {
    SSIPeripheral parent_obj;
    void *accel;
    bool high;                      /* its select line (input "select"): high is not selected */
};

static uint32_t pi3b_spi_accel_transfer(SSIPeripheral *dev, uint32_t val)
{
    Pi3bSpiAccel *d = PI3B_SPI_ACCEL(dev);

    /* (the bus ORs what its devices send: one not selected sends nothing) */
    return d->high ? 0 : pb_host_accel_byte(d->accel, val);
}

static void pi3b_spi_accel_select(void *opaque, int n, int level)
{
    Pi3bSpiAccel *d = opaque;

    if (!!level != d->high) {
        d->high = level;
        pb_host_accel_select(d->accel, !level);
    }
}

static void pi3b_spi_accel_realize(SSIPeripheral *dev, Error **errp)
{
    Pi3bSpiAccel *d = PI3B_SPI_ACCEL(dev);

    d->high = true;
    qdev_init_gpio_in_named(DEVICE(dev), pi3b_spi_accel_select, "select", 1);
}

static void pi3b_spi_accel_class_init(ObjectClass *oc, const void *data)
{
    SSIPeripheralClass *k = SSI_PERIPHERAL_CLASS(oc);

    k->realize = pi3b_spi_accel_realize;
    k->transfer = pi3b_spi_accel_transfer;
    k->cs_polarity = SSI_CS_NONE;   /* (its select is its own input, which starts high: not selected) */
}

/* the accelerometer, where the description has one on CE0: on SPI0's bus, its select GPIO8's output */
static void pi3b_spi_accel(Pi3bState *s)
{
    BCMSocPeripheralBaseState *ps = BCM_SOC_PERIPHERALS_BASE(&s->soc.peripherals);
    void *accel = pb_host_accel_new(s->accel_desc, s->world, PI3B_ACCEL_CS_GPIO);
    DeviceState *dev;

    if (!accel) {
        return;
    }
    dev = qdev_new(TYPE_PI3B_SPI_ACCEL);
    PI3B_SPI_ACCEL(dev)->accel = accel;
    ssi_realize_and_unref(dev, ps->spi[0].bus, &error_fatal);
    qdev_connect_gpio_out(DEVICE(&s->soc.peripherals.gpio), PI3B_ACCEL_CS_GPIO, qdev_get_gpio_in_named(dev, "select", 0));
}

static void pi3b_add_param(GArray *to, const char *nv)
{
    const char *eq = strchr(nv, '=');
    Pi3bParam p = {
        .name = eq ? g_strndup(nv, eq - nv) : g_strdup(nv),
        .value = g_strdup(eq ? eq + 1 : ""),
    };
    g_array_append_val(to, p);
}

/* reads the plan (boot-plan=FILE) */
static void pi3b_read_plan(Pi3bState *s)
{
    g_autofree char *text = NULL;
    g_autofree char *dir = NULL;
    g_auto(GStrv) lines = NULL;
    GError *gerr = NULL;
    Pi3bOverlay *cur = NULL;

    s->params = g_array_new(false, true, sizeof(Pi3bParam));
    s->overlays = g_array_new(false, true, sizeof(Pi3bOverlay));
    s->revision = PI3B_BOARD_REV;
    s->gpu_mem = PI3B_GPU_MEM_MIB;
    if (!s->firmware) {
        return;
    }
    if (!g_file_get_contents(s->firmware, &text, NULL, &gerr)) {
        error_report("raspi3b-scribbler: boot-plan=%s: %s", s->firmware, gerr->message);
        exit(1);
    }
    dir = g_path_get_dirname(s->firmware);
    lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        char *l = g_strstrip(lines[i]);
        char *sp = strchr(l, ' ');
        const char *arg = sp ? g_strchug(sp + 1) : "";

        if (!*l || *l == '#') {
            continue;
        }
        if (sp) {
            *sp = 0;
        }
        if (!strcmp(l, "base")) {
            s->base = g_build_filename(dir, arg, NULL);
        } else if (!strcmp(l, "param")) {
            pi3b_add_param(s->params, arg);
        } else if (!strcmp(l, "overlay")) {
            Pi3bOverlay o = { .file = g_build_filename(dir, arg, NULL),
                              .params = g_array_new(false, true, sizeof(Pi3bParam)) };
            g_array_append_val(s->overlays, o);
            cur = &g_array_index(s->overlays, Pi3bOverlay, s->overlays->len - 1);
        } else if (!strcmp(l, "oparam") && cur) {
            pi3b_add_param(cur->params, arg);
        } else if (!strcmp(l, "serial")) {
            s->serial = g_ascii_strtoull(arg, NULL, 0);
        } else if (!strcmp(l, "revision")) {
            s->revision = g_ascii_strtoull(arg, NULL, 0);
        } else if (!strcmp(l, "model")) {
            s->model = g_strdup(arg);
        } else if (!strcmp(l, "gpu_mem")) {
            s->gpu_mem = g_ascii_strtoull(arg, NULL, 0);
        } else if (!strcmp(l, "mac")) {
            unsigned m[6];

            if (sscanf(arg, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) {
                error_report("raspi3b-scribbler: %s: mac %s not understood", s->firmware, arg);
                exit(1);
            }
            for (int k = 0; k < 6; k++) {
                s->mac[k] = m[k];
            }
            s->has_mac = true;
        } else {
            warn_report("raspi3b-scribbler: %s: \"%s\" not understood", s->firmware, l);
        }
    }
    if (s->gpu_mem < 16 || s->gpu_mem > 944) {
        error_report("raspi3b-scribbler: gpu_mem %u MiB: 16 to 944", s->gpu_mem);
        exit(1);
    }
}

/* a file's bytes in a buffer `extra` bytes larger, opened as a tree (for overlays: changed in place) */
static void *pi3b_load_fdt(const char *file, size_t extra, size_t *size)
{
    g_autofree char *raw = NULL;
    gsize len;
    GError *gerr = NULL;
    void *fdt;

    if (!g_file_get_contents(file, &raw, &len, &gerr)) {
        error_report("raspi3b-scribbler: %s: %s", file, gerr->message);
        exit(1);
    }
    if (fdt_check_header(raw) || fdt_totalsize(raw) > len) {
        error_report("raspi3b-scribbler: %s is not a device tree", file);
        exit(1);
    }
    *size = len + extra;
    fdt = g_malloc0(*size);
    if (fdt_open_into(raw, fdt, *size)) {
        error_report("raspi3b-scribbler: %s: cannot be opened", file);
        exit(1);
    }
    return fdt;
}

/*
 * Sets the parameters on a tree.  `later`: where an overlay has no such parameter, it is kept there
 * for the base tree (the firmware's rule: a dtparam after a dtoverlay is the overlay's if it has it,
 * else the base's - MainsailOS's dtparam=i2c_arm=on follows dtoverlay=disable-bt).
 */
static void pi3b_params(void *fdt, GArray *params, const char *what, GArray *later)
{
    char err[RFW_ERR];

    for (guint i = 0; i < params->len; i++) {
        Pi3bParam *p = &g_array_index(params, Pi3bParam, i);
        int r = rfw_param(fdt, p->name, p->value, err);

        if (r == 1 && later) {
            Pi3bParam q = { .name = g_strdup(p->name), .value = g_strdup(p->value) };
            g_array_append_val(later, q);
        } else if (r == 1) {
            /* as the firmware: an unknown parameter is reported and left */
            warn_report("raspi3b-scribbler: %s has no parameter \"%s\"", what, p->name);
        } else if (r < 0) {
            warn_report("raspi3b-scribbler: %s, %s=%s: %s", what, p->name, p->value, err);
        }
    }
}

/* the device tree as the firmware hands it to Linux (arm_boot_info.get_dtb) */
static void *pi3b_get_dtb(const struct arm_boot_info *binfo, int *sizep)
{
    RaspiBaseMachineState *rb = container_of(binfo, RaspiBaseMachineState, binfo);
    Pi3bState *s = PI3B_MACHINE(rb);
    MachineState *ms = MACHINE(s);
    size_t room = PI3B_DTB_ROOM, size;
    char err[RFW_ERR];
    void *fdt;

    for (guint i = 0; i < s->overlays->len; i++) {
        g_autofree char *raw = NULL;
        gsize len = 0;

        if (g_file_get_contents(g_array_index(s->overlays, Pi3bOverlay, i).file, &raw, &len, NULL)) {
            room += 2 * len;
        }
    }
    fdt = pi3b_load_fdt(s->base, room, &size);
    pi3b_params(fdt, s->params, "the board's device tree", NULL);
    for (guint i = 0; i < s->overlays->len; i++) {
        Pi3bOverlay *o = &g_array_index(s->overlays, Pi3bOverlay, i);
        size_t osize;
        void *ov = pi3b_load_fdt(o->file, 16 * KiB, &osize);
        g_autofree char *name = g_path_get_basename(o->file);
        g_autoptr(GArray) later = g_array_new(false, true, sizeof(Pi3bParam));
        int r;

        pi3b_params(ov, o->params, name, later);
        r = fdt_overlay_apply(fdt, ov);
        g_free(ov);
        if (r) {
            /* the firmware leaves out an overlay that does not apply, and so does this */
            warn_report("raspi3b-scribbler: overlay %s not applied: %s", name, fdt_strerror(r));
            g_free(fdt);
            fdt = pi3b_load_fdt(s->base, room, &size);      /* (fdt_overlay_apply leaves it damaged) */
            pi3b_params(fdt, s->params, "the board's device tree", NULL);
            for (guint k = 0; k < i; k++) {
                Pi3bOverlay *p = &g_array_index(s->overlays, Pi3bOverlay, k);
                void *again = pi3b_load_fdt(p->file, 16 * KiB, &osize);
                g_autoptr(GArray) again_later = g_array_new(false, true, sizeof(Pi3bParam));

                pi3b_params(again, p->params, "", again_later);
                fdt_overlay_apply(fdt, again);
                pi3b_params(fdt, again_later, "the board's device tree", NULL);
                g_free(again);
            }
        }
        /* the overlay's parameters it has not: the base tree's */
        pi3b_params(fdt, later, "the board's device tree", NULL);
    }
    if (rfw_fixups(fdt, s->serial, s->revision, s->model, s->has_mac ? s->mac : NULL, err) < 0) {
        error_report("raspi3b-scribbler: %s", err);
        exit(1);
    }
    /* console=serial0: the UART the alias leads to (QEMU sets bootargs from the command line next) */
    if (ms->kernel_cmdline && *ms->kernel_cmdline) {
        char *c = rfw_cmdline(fdt, ms->kernel_cmdline);

        g_free(ms->kernel_cmdline);
        ms->kernel_cmdline = g_strdup(c);
        free(c);
    }
    fdt_pack(fdt);
    size = fdt_totalsize(fdt) + PI3B_DTB_ROOM;
    fdt = g_realloc(fdt, size);
    fdt_open_into(fdt, fdt, size);
    *sizep = size;
    return fdt;
}

/* the LAN9514: its hub in the SoC's USB port, the Ethernet chip in the hub's first port */
static void pi3b_lan9514(Pi3bState *s)
{
    BCMSocPeripheralBaseState *ps = BCM_SOC_PERIPHERALS_BASE(&s->soc.peripherals);
    USBBus *bus = &ps->dwc2.bus;
    USBDevice *hub, *eth;

    hub = USB_DEVICE(qdev_new("scribbler-lan9514-hub"));
    qdev_prop_set_string(DEVICE(hub), "port", "1");
    usb_realize_and_unref(hub, bus, &error_fatal);
    eth = USB_DEVICE(qdev_new("scribbler-smsc95xx"));
    qdev_prop_set_string(DEVICE(eth), "port", "1.1");
    qemu_configure_nic_device(DEVICE(eth), true, "lan9514");
    if (s->has_mac) {
        MACAddr m;

        memcpy(m.a, s->mac, 6);
        qdev_prop_set_macaddr(DEVICE(eth), "mac", m.a);
    }
    usb_realize_and_unref(eth, bus, &error_fatal);
}

static void pi3b_init(MachineState *machine)
{
    Pi3bState *s = PI3B_MACHINE(machine);
    RaspiBaseMachineState *rb = RASPI_BASE_MACHINE(machine);
    BCM283XState *soc = &s->soc;
    BCMSocPeripheralBaseState *ps;

    pi3b_read_plan(s);
    if (!s->base) {
        if (!machine->dtb) {
            error_report("raspi3b-scribbler: no device tree (boot-plan=FILE with a \"base\" line, or -dtb)");
            exit(1);
        }
        s->base = g_strdup(machine->dtb);
    }
    /* the tree is the firmware's (pi3b_get_dtb), not QEMU's -dtb as it is */
    g_free(machine->dtb);
    machine->dtb = NULL;
    rb->binfo.get_dtb = pi3b_get_dtb;
    rb->binfo.board_id = MACH_TYPE_BCM2708;

    object_initialize_child(OBJECT(machine), "soc", soc, TYPE_BCM2837);
    ps = BCM_SOC_PERIPHERALS_BASE(&soc->peripherals);
    object_property_set_uint(OBJECT(soc), "vcram-size", (uint64_t)s->gpu_mem * MiB, &error_fatal);
    qdev_connect_clock_in(DEVICE(&ps->aux), "clk", qdev_get_clock_out(DEVICE(&ps->cprman), "vpu-out"));

    raspi_base_machine_init(machine, &soc->parent_obj);
    pi3b_lan9514(s);
    pi3b_spi_accel(s);
}

static char *pi3b_get_accel_desc(Object *obj, Error **errp)
{
    return g_strdup(PI3B_MACHINE(obj)->accel_desc);
}

static void pi3b_set_accel_desc(Object *obj, const char *value, Error **errp)
{
    Pi3bState *s = PI3B_MACHINE(obj);

    g_free(s->accel_desc);
    s->accel_desc = g_strdup(value);
}

static char *pi3b_get_world(Object *obj, Error **errp)
{
    return g_strdup(PI3B_MACHINE(obj)->world);
}

static void pi3b_set_world(Object *obj, const char *value, Error **errp)
{
    Pi3bState *s = PI3B_MACHINE(obj);

    g_free(s->world);
    s->world = g_strdup(value);
}

static char *pi3b_get_firmware(Object *obj, Error **errp)
{
    return g_strdup(PI3B_MACHINE(obj)->firmware);
}

static void pi3b_set_firmware(Object *obj, const char *value, Error **errp)
{
    Pi3bState *s = PI3B_MACHINE(obj);

    g_free(s->firmware);
    s->firmware = g_strdup(value);
}

/* the generic timer's rate (the CPUs are made inside the SoC's realize: a property of this machine's CPUs) */
static GlobalProperty pi3b_compat[] = {
    { ARM_CPU_TYPE_NAME("cortex-a53"), "cntfrq", stringify(PI3B_TIMER_HZ) },
};

static void pi3b_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    RaspiBaseMachineClass *rmc = RASPI_BASE_MACHINE_CLASS(oc);

    rmc->board_rev = PI3B_BOARD_REV;
    raspi_machine_class_common_init(mc, rmc->board_rev);
    mc->desc = "Raspberry Pi 3 Model B as a printer's computer (scribbler)";
    mc->init = pi3b_init;
    mc->auto_create_sdcard = true;
    compat_props_add(mc->compat_props, pi3b_compat, G_N_ELEMENTS(pi3b_compat));
    object_class_property_add_str(oc, "boot-plan", pi3b_get_firmware, pi3b_set_firmware);
    object_class_property_set_description(oc, "boot-plan",
        "the start the VideoCore firmware would make: a plan file of the launcher's (see raspi3b_scribbler.c)");
    object_class_property_add_str(oc, "accel-desc", pi3b_get_accel_desc, pi3b_set_accel_desc);
    object_class_property_set_description(oc, "accel-desc",
        "the printer's description (printer.json): an ADXL345 it has on \"host:gpio8\" is on SPI0, CE0");
    object_class_property_add_str(oc, "world", pi3b_get_world, pi3b_set_world);
    object_class_property_set_description(oc, "world", "the printer's World, the file its chips' emulators share (world=)");
}

static const TypeInfo pi3b_types[] = {
    {
        .name = TYPE_PI3B_SPI_ACCEL,
        .parent = TYPE_SSI_PERIPHERAL,
        .instance_size = sizeof(Pi3bSpiAccel),
        .class_init = pi3b_spi_accel_class_init,
    },
    {
        .name = TYPE_PI3B_MACHINE,
        .parent = TYPE_RASPI_BASE_MACHINE,
        .instance_size = sizeof(Pi3bState),
        .class_init = pi3b_class_init,
        .interfaces = aarch64_machine_interfaces,
    },
};

DEFINE_TYPES(pi3b_types)
