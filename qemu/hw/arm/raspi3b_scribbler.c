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
 *         rsts 0x...                PM_RSTS as the last reset left it, after a reboot within the run (pi3b_ended):
 *                                   the watchdog's mark (HADWRH) survives a reset on the board, and so here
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
 *   - The Wi-Fi chip on the Arasan controller (wifi=, pi3b_wifi), the ASB in front of V3D/ISP/H.264
 *     (pi3b_asb), and the card slot back on the SD host controller at every reset (pi3b_reset).
 *   - raspi02w-scribbler: the Raspberry Pi Zero 2 W (512 MB, no LAN9514, the 43436P Wi-Fi chip).
 *     usb-hub=usb2|usb1|none: a four-port hub in its one USB port, as people plug in for more than
 *     one device (usb2: a USB 2.0 high-speed one, scribbler-usb2-hub; usb1: QEMU's USB 1.1 usb-hub);
 *     its sockets are "1.1" ... "1.4".  The default, none: whatever goes in the port is plugged
 *     straight in ("1").
 *
 *   - The PL011 is a chip's line ("lossless", pl011.c): while the Pi has the port closed, what
 *     the board sends is lost, as on the wire, instead of holding the board's emulator up.
 *
 * Not modelled here: the 40-pin header's UART routing by GPIO14/15's function (the PL011 is the
 * first -serial, the mini UART the second, as in raspi3b), GPIO inputs and their interrupts,
 * Bluetooth, HDMI (vc4/v3d), sound.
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
#include "hw/sd/sd.h"
#include "hw/sd/sdhci.h"
#include "hw/core/irq.h"
#include "system/reset.h"
#include "system/runstate.h"
#include "target/arm/cpu-qom.h"
#include "net/net.h"
#include "qom/object.h"
#include <libfdt.h>

#include "../misc/scribbler_bcm43430.h"
#include "../misc/scribbler_bcm2835_wdog.h"
#include "raspi_firmware.c.inc"

#define PI3B_BOARD_REV      0xa02082    /* Pi 3 Model B rev 1.2, 1 GB, Sony UK */
#define PI02W_BOARD_REV     0x902120    /* Pi Zero 2 W rev 1.0, 512 MB, Sony UK */
#define PI3B_TIMER_HZ       19200000
#define PI3B_GPU_MEM_MIB    64          /* the firmware's default on a 1 GB board */
#define PI3B_DTB_ROOM       (256 * KiB) /* room for what QEMU adds after the plan (memory, chosen) */

#define PI3B_ACCEL_CS_GPIO  8           /* SPI0's CE0 */

/* printer_boards.c (host_accel.c.inc) */
void *pb_host_accel_new(const char *desc_path, const char *world_path, int gpio);
void pb_host_accel_select(void *h, bool selected);
uint8_t pb_host_accel_byte(void *h, uint8_t out);

#define TYPE_PI3B_MACHINE MACHINE_TYPE_NAME("raspi3b-scribbler")
#define TYPE_PI02W_MACHINE MACHINE_TYPE_NAME("raspi02w-scribbler")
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
    uint32_t rsts;                  /* PM_RSTS after the reboot this start follows (has_rsts) */
    bool has_rsts;
    /* an accelerometer on SPI0 (CE0), where the printer's description has one there */
    char *accel_desc, *world;
    /* the Wi-Fi chip (wifi=): its name, and the line its "host wake" would be on (not wired on these boards) */
    char *wifi;
    qemu_irq wifi_wake;
    /* the Zero 2 W: a hub in its one USB port (usb-hub=) */
    char *usb_hub;
    /* the AXI bridges in front of V3D, ISP and H.264 (the ASB) */
    MemoryRegion asb;
    uint32_t asb_ctrl[8];
    /* told of the emulator's end: a reboot of the system's own (with -action reboot=shutdown) */
    Notifier ended;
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
    s->revision = RASPI_BASE_MACHINE_GET_CLASS(s)->board_rev;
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
        } else if (!strcmp(l, "rsts")) {
            s->rsts = g_ascii_strtoull(arg, NULL, 0);
            s->has_rsts = true;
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

/*
 * The Wi-Fi chip, an SDIO card on the Arasan controller's bus (GPIO34-39, "mmcnr" in the board's tree): the
 * Pi 3B's BCM43438 (it reports itself as BCM43430 revision 1), the Zero 2 W's Synaptics/Cypress 43436P
 * (BCM43430 revision 2, on boards made from November 2025) or its earlier 43436S (revision 1)
 * [Raspberry Pi PCN 38]. Linux's brcmfmac picks the firmware by that revision: brcmfmac43430-sdio for
 * revision 1, brcmfmac43430b0-sdio (the 43436's on a Zero 2 W) for 2.  Its enable line WL_ON is raised by
 * the VideoCore firmware before Linux starts and its interrupt reaches the SoC through the SDIO bus (the
 * trees have no out-of-band interrupt): the chip is on from the start, and its interrupt is the
 * controller's Card Interrupt.  The memory card slot is on the SD host controller (GPIO48-53, ALT0) from
 * the start, as the firmware leaves it, so that the Arasan controller never sees the card.
 * "-nic ...,model=bcm43430" is the chip's network; without one it finds no network.
 */
static void pi3b_wifi(Pi3bState *s)
{
    BCMSocPeripheralBaseState *ps = BCM_SOC_PERIPHERALS_BASE(&s->soc.peripherals);
    BusState *slot = qdev_get_child_bus(DEVICE(&s->soc), "sd-bus");
    unsigned rev;

    sdbus_reparent_card(SD_BUS(slot), &ps->sdhost.sdbus);
    if (!g_strcmp0(s->wifi, "none")) {
        return;
    }
    if (!g_strcmp0(s->wifi, "bcm43438") || !g_strcmp0(s->wifi, "43436s")) {
        rev = 1;
    } else if (!g_strcmp0(s->wifi, "43436p")) {
        rev = 2;
    } else {
        error_report("raspi3b-scribbler: wifi=%s: bcm43438, 43436p, 43436s or none", s->wifi);
        exit(1);
    }
    scribbler_bcm43430_init(BUS(&ps->sdhci.sdbus), &s->wifi_wake, "bcm43430", false);
    scribbler_bcm43430_chip_rev(rev);
    scribbler_bcm43430_card_irq(qemu_allocate_irq(sdhci_sdio_card_irq, &ps->sdhci, 0));
    sdbus_set_inserted(&ps->sdhci.sdbus, true);
}

/*
 * A reset (the system's reboot, the watchdog): QEMU's GPIO model puts every pin back to an input, and with
 * GPIO48-53 its card slot on the Arasan controller.  On the board the VideoCore firmware then starts from
 * the card again on the SD host controller (GPIO48-53, ALT0) before Linux runs: the card goes back there,
 * so that the Arasan controller only ever has the Wi-Fi chip.
 */
static void pi3b_reset(MachineState *machine, ResetType type)
{
    Pi3bState *s = PI3B_MACHINE(machine);
    BCMSocPeripheralBaseState *ps = BCM_SOC_PERIPHERALS_BASE(&s->soc.peripherals);

    qemu_devices_reset(type);
    sdbus_reparent_card(&ps->sdhci.sdbus, &ps->sdhost.sdbus);
    if (s->has_rsts) {
        /* a start after a reboot within the run: PM_RSTS as that reset left it (pi3b_ended) */
        ps->powermgt.rsts = s->rsts;
    }
}

/*
 * The board's firmware reads the card's config.txt and cmdline.txt again at every start, a reboot of the system's
 * own too; Raspberry Pi OS's first start changes the disk's ID and cmdline.txt before its reboot.  This machine is
 * given the firmware's part once, by the program that starts it (host/core/src/rpiboot.rs).  So, run with
 * "-action reboot=shutdown", a reboot (the system's, its watchdog's, a reset asked for) ends the emulator after it
 * leaves PI3B_REBOOTED in the folder it runs in: the program then does the firmware's part again from the card and
 * starts the board anew.
 */
#define PI3B_REBOOTED "rebooted"

static void pi3b_ended(Notifier *n, void *data)
{
    ShutdownCause cause = *(ShutdownCause *)data;

    if (cause == SHUTDOWN_CAUSE_GUEST_RESET || cause == SHUTDOWN_CAUSE_HOST_QMP_SYSTEM_RESET) {
        /*
         * and what PM_RSTS says after the reset, for the next start's plan ("rsts"): a reset of the board keeps
         * the register, with HADWRH where the watchdog did it (a reboot of the system's own, or the watchdog
         * running out: Linux reboots through the watchdog too)
         */
        Pi3bState *s = container_of(n, Pi3bState, ended);
        BCMSocPeripheralBaseState *ps = BCM_SOC_PERIPHERALS_BASE(&s->soc.peripherals);
        ScribblerWdog w = { .rstc = ps->powermgt.rstc, .rsts = ps->powermgt.rsts, .fired = ps->powermgt.wdog_fired };
        g_autofree char *said = NULL;

        wdog_reset(&w);
        said = g_strdup_printf("reboot\nrsts %#x\n", w.rsts);
        g_file_set_contents(PI3B_REBOOTED, said, -1, NULL);
    }
}

/*
 * The ASB (0x7e00a000): the AXI bridges in front of the V3D, ISP and H.264 blocks, which Linux's power-domain
 * driver (bcm2835-power) stops before it powers a block down and lets go after.  QEMU's raspi has nothing
 * there, and the driver's first read of it was a bus error that killed the kernel's deferred probing (on
 * the Zero 2 W before the SD card's controller probed).  Each bridge's control register: REQ_STOP (bit 0)
 * written, ACK (bit 1) follows it, as the bridge does once it has stopped or let go; the ID at 0x20 is "brdg".
 * Writes carry the PM password in their top byte (0x5a).  [Linux drivers/pmdomain/bcm/bcm2835-power.c]
 */
#define PI3B_ASB_OFFSET     0xa000
#define PI3B_ASB_BRDG_ID    0x62726467

static uint64_t pi3b_asb_read(void *opaque, hwaddr addr, unsigned size)
{
    Pi3bState *s = opaque;

    if (addr == 0x20) {
        return PI3B_ASB_BRDG_ID;
    }
    if (addr < 0x20 && !(addr & 3)) {
        uint32_t v = s->asb_ctrl[addr / 4];

        return addr ? (v & ~2u) | (v & 1 ? 2 : 0) : v;    /* (0x00: the version) */
    }
    return 0;
}

static void pi3b_asb_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    Pi3bState *s = opaque;

    if (addr && addr < 0x20 && !(addr & 3) && (val >> 24) == 0x5a) {
        s->asb_ctrl[addr / 4] = val & 0x00ffffff;
    }
}

static const MemoryRegionOps pi3b_asb_ops = {
    .read = pi3b_asb_read,
    .write = pi3b_asb_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void pi3b_asb(Pi3bState *s)
{
    BCMSocPeripheralBaseState *ps = BCM_SOC_PERIPHERALS_BASE(&s->soc.peripherals);

    memory_region_init_io(&s->asb, OBJECT(s), &pi3b_asb_ops, s, "bcm2835-asb", 0x24);
    memory_region_add_subregion_overlap(&ps->peri_mr, PI3B_ASB_OFFSET, &s->asb, 1);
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

/* the Zero 2 W (raspi02w-scribbler): the same SoC (in the RP3A0 package) with 512 MB, no LAN9514 */
static bool pi3b_zero2w(Pi3bState *s)
{
    return RASPI_BASE_MACHINE_GET_CLASS(s)->board_rev == PI02W_BOARD_REV;
}

/* a hub a person put in the Zero 2 W's one USB port (usb-hub=): four sockets, "1.1" to "1.4" */
static void pi3b_usb_hub(Pi3bState *s)
{
    BCMSocPeripheralBaseState *ps = BCM_SOC_PERIPHERALS_BASE(&s->soc.peripherals);
    USBDevice *hub;
    bool usb1;

    if (!s->usb_hub || !strcmp(s->usb_hub, "none")) {
        return;
    }
    if (!pi3b_zero2w(s)) {
        error_report("usb-hub=%s: only on the Zero 2 W (the Pi 3B's port has its LAN9514's hub)", s->usb_hub);
        exit(1);
    }
    usb1 = !strcmp(s->usb_hub, "usb1");
    if (!usb1 && strcmp(s->usb_hub, "usb2")) {
        error_report("usb-hub=%s: usb2, usb1 or none", s->usb_hub);
        exit(1);
    }
    hub = USB_DEVICE(qdev_new(usb1 ? "usb-hub" : "scribbler-usb2-hub"));
    qdev_prop_set_string(DEVICE(hub), "port", "1");
    qdev_prop_set_uint32(DEVICE(hub), "ports", 4);
    usb_realize_and_unref(hub, &ps->dwc2.bus, &error_fatal);
}

static void pi3b_init(MachineState *machine)
{
    Pi3bState *s = PI3B_MACHINE(machine);
    RaspiBaseMachineState *rb = RASPI_BASE_MACHINE(machine);
    BCM283XState *soc = &s->soc;
    BCMSocPeripheralBaseState *ps;

    s->ended.notify = pi3b_ended;
    qemu_register_shutdown_notifier(&s->ended);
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
    /* the PL011 on the header's GPIO14/15: a controller board's line, which a port nobody has open does not hold up (pl011.c) */
    object_property_set_bool(OBJECT(&ps->uart0), "lossless", true, &error_fatal);
    qdev_connect_clock_in(DEVICE(&ps->aux), "clk", qdev_get_clock_out(DEVICE(&ps->cprman), "vpu-out"));

    raspi_base_machine_init(machine, &soc->parent_obj);
    if (!s->wifi) {
        s->wifi = g_strdup(pi3b_zero2w(s) ? "43436p" : "bcm43438");
    }
    pi3b_wifi(s);
    pi3b_asb(s);
    if (!pi3b_zero2w(s)) {
        pi3b_lan9514(s);            /* (the Zero 2 W has no Ethernet and no hub: its one USB port is the SoC's) */
    }
    pi3b_usb_hub(s);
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

static char *pi3b_get_wifi(Object *obj, Error **errp)
{
    return g_strdup(PI3B_MACHINE(obj)->wifi);
}

static void pi3b_set_wifi(Object *obj, const char *value, Error **errp)
{
    Pi3bState *s = PI3B_MACHINE(obj);

    g_free(s->wifi);
    s->wifi = g_strdup(value);
}

static char *pi3b_get_usb_hub(Object *obj, Error **errp)
{
    return g_strdup(PI3B_MACHINE(obj)->usb_hub);
}

static void pi3b_set_usb_hub(Object *obj, const char *value, Error **errp)
{
    Pi3bState *s = PI3B_MACHINE(obj);

    g_free(s->usb_hub);
    s->usb_hub = g_strdup(value);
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
    mc->reset = pi3b_reset;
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
    object_class_property_add_str(oc, "wifi", pi3b_get_wifi, pi3b_set_wifi);
    object_class_property_set_description(oc, "wifi",
        "the Wi-Fi chip: bcm43438 (the Pi 3B's, the default), 43436p or 43436s (the Zero 2 W's), none");
}

/*
 * The Raspberry Pi Zero 2 W: the Pi 3B's machine with the Zero 2 W's revision code (512 MB; the RAM
 * QEMU's raspi base gives follows it), no LAN9514 (the SoC's USB port is the board's micro-USB OTG
 * socket, host mode through an OTG adapter: a controller board plugs straight in, or through a hub),
 * and the 43436P Wi-Fi chip by default.
 */
static void pi02w_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    RaspiBaseMachineClass *rmc = RASPI_BASE_MACHINE_CLASS(oc);

    rmc->board_rev = PI02W_BOARD_REV;
    raspi_machine_class_common_init(mc, rmc->board_rev);
    mc->desc = "Raspberry Pi Zero 2 W as a printer's computer (scribbler)";
    object_class_property_add_str(oc, "usb-hub", pi3b_get_usb_hub, pi3b_set_usb_hub);
    object_class_property_set_description(oc, "usb-hub",
        "a four-port hub in the USB port (sockets 1.1 to 1.4): usb2 (high speed), usb1 (QEMU's full-speed one) or none (the default)");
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
    {
        .name = TYPE_PI02W_MACHINE,
        .parent = TYPE_PI3B_MACHINE,
        .class_init = pi02w_class_init,
    },
};

DEFINE_TYPES(pi3b_types)
