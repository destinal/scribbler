/*
 * The Snapmaker U1's main chip simulated (an AT32F403A; klipper_sim_snapmaker.c.inc has its
 * firmware's own commands) on the simulated printer: what klipper_sim_board.c.inc needs beyond
 * the chips it knew.  Included by it.
 *
 *  - Klipper's line is the chip's UART (the first "serial", as an emulated F403A's UART5), at the
 *    dictionary's 921600 baud;
 *  - the X and Y motors' drivers are TMC2240s on two SPI buses: a transfer to a driver's select
 *    pin goes to the board's driver model whole (driver_spi_byte(), a datagram of five bytes, the
 *    answer to the one before coming back with it), as an emulated chip's bytes reach it one by
 *    one; any other select pin is klipper_sim_board.c.inc's (accelerometers, a screen);
 *  - the chip's USB port stays what the firmware makes it, Klipper's USB-to-CAN bridge
 *    (klipper_sim_usb.c.inc), on the chip's USB cable (the third "serial"): the printer's start
 *    script waits for this device and reads the firmware's version off its product string, and
 *    flashes the chip anew if it is not the one it expects.  The device is made from the chip's
 *    program file, anew at each reset of the chip.  A frame the printer sends through the bridge
 *    goes onto the chip's CAN bus if the board has joined one (GD32State.can_sent); frames from
 *    that bus are not brought back (nothing is on the U1's bus).
 *  - a new program for the chip, which the printer's updater gives to the chip's ROM loader over
 *    USB (DFU; the board's end of the cable plays that loader, usb_chip_link.c), is kept as an
 *    emulated chip's is - written whole to the file the chip's flash is kept in, in one step - and
 *    the chip starts again: klipper_sim_board.c.inc's look at that file (sim_flash_look()) makes
 *    the model speak by the new program's dictionary, and the USB device here is made anew from
 *    it, so the updater reads the new version off it.
 *
 * And the U1's tool heads (AT32F415s, each on its USB port alone): they are flashed the same
 * way, so their device takes a program too (sim_usb_program()), and at the chip's next start
 * the model and the USB device are both made anew from it (sim_usb_reload()).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

typedef struct SimU1 {
    KsUsb usb;
    CharFrontend chr;
    QEMUTimer *timer;
} SimU1;

/*
 * A new program for a simulated chip from its ROM's DFU loader ('W' pieces, 'F' its length: KsUsbHw.program),
 * as stm32_usbfs.c's chip_program_message() keeps an emulated chip's.  One chip to an emulator.
 */
static uint8_t *sim_new_program;

static void sim_usb_program(void *opaque, char type, const uint8_t *body, unsigned len)
{
    SimChip *c = opaque;
    GD32State *s = c->mcu;
    const char *name = c->board->d->mcu_name[c->board->chip];
    uint32_t at, n, size = s->flash_size;

    if (len < 4 || !size) {
        return;
    }
    at = ldl_le_p(body);
    if (!sim_new_program) {
        sim_new_program = g_malloc(size);
        memset(sim_new_program, 0xff, size);
    }
    if (type == 'W') {
        n = len - 4;
        if (at < size && n <= size - at) {
            memcpy(sim_new_program + at, body + 4, n);
        }
        return;
    }
    if (at < 8 || at > size) {
        warn_report("simulated chip \"%s\": a new program of %u bytes does not fit the chip's flash (%u): not kept", name, at, size);
    } else if (!s->boot_flash_path) {
        warn_report("simulated chip \"%s\": a new program of %u bytes came from its DFU loader, and there is no file to keep it in: the chip goes on as before", name, at);
    } else {
        g_autofree char *tmp = g_strconcat(s->boot_flash_path, ".new", NULL);
        g_autoptr(GError) err = NULL;

        if (!g_file_set_contents(tmp, (const char *)sim_new_program, at, &err) || g_rename(tmp, s->boot_flash_path) != 0) {
            warn_report("simulated chip \"%s\": its new program could not be kept in %s: %s", name, s->boot_flash_path, err ? err->message : g_strerror(errno));
        } else {
            info_report("simulated chip \"%s\": a new program (%u bytes, from its DFU loader) is in its flash; the chip starts again", name, at);
            sim_restart(c);
        }
    }
    g_clear_pointer(&sim_new_program, g_free);
}

static bool sim_load(SimChip *c, const char *path, char **why, char **fw_out, size_t *fw_len_out);

/*
 * A chip on its USB port alone, a new program in its flash's file (sim_flash_look()): the model speaks by that
 * program's dictionary and the USB device is the one that program makes.  Only a U1 head (an AT32F415) yet;
 * false, and nothing changed: another kind of chip, or a file that cannot be this chip's.
 */
static bool sim_usb_reload(SimChip *c, const char *path, char **why)
{
    BoardState *s = c->board;
    g_autofree char *fw = NULL;
    gsize len;
    KsUsb made;
    char reason[200];

    if (s->d->at32[s->chip] != AT32_F415 || !g_file_get_contents(path, &fw, &len, NULL)) {
        return false;
    }
    if (!ksusb_init(&made, &c->usb->hw, (const uint8_t *)fw, len, c->mcu->uid, reason, sizeof(reason)) || made.bridge) {
        *why = g_strdup_printf("%s", made.bridge ? "its USB device is not a serial port" : reason);
        return false;
    }
    if (!sim_load(c, path, why, NULL, NULL)) {
        return false;
    }
    made.parser = c->usb->parser;       /* (what was last heard on the cable stays) */
    *c->usb = made;
    return true;
}

/* bytes to what is selected by cs_pin: one of the chip's stepper drivers on SPI, else whatever else the board has there */
static bool sim_u1_spi(void *opaque, int cs_pin, const uint8_t *out, uint8_t *in, int len)
{
    SimChip *c = opaque;
    BoardState *s = c->board;
    int i, n;

    for (i = 0; i < s->d->ndriver && cs_pin >= 0; i++) {
        Driver *d = &s->driver[i];

        if (d->cs_pin == NOPIN || d->cs_pin != (s->chip << 8 | cs_pin)) {
            continue;
        }
        d->spi_n = 0;                   /* selected: a datagram begins */
        for (n = 0; n < len; n++) {
            in[n] = driver_spi_byte(d, out[n]);
        }
        return true;
    }
    return sim_spi(opaque, cs_pin, out, in, len);
}

/* ---- the USB port: the CAN bridge's device on the chip's cable ---- */

static void sim_u1_cable(void *opaque, const uint8_t *msg, int len)
{
    SimChip *c = opaque;

    qemu_chr_fe_write_all(&c->u1->chr, msg, len);
}

static void sim_u1_usb_rx(void *opaque, const uint8_t *buf, int len)
{
    /* (a serial port's bytes: the bridge has none) */
}

static void sim_u1_can(void *opaque, uint32_t id, const uint8_t *data, int dlc)
{
    SimChip *c = opaque;
    BxCanFrame f = { .id = id & 0x1fffffff, .ext = id >> 31, .rtr = id >> 30 & 1, .len = dlc };

    memcpy(f.data, data, MIN(dlc, 8));
    if (c->mcu->can_sent) {
        c->mcu->can_sent(c->mcu->board, &f);
    }
}

static int sim_u1_can_receive(void *opaque)
{
    return 4096;
}

static void sim_u1_receive(void *opaque, const uint8_t *buf, int size)
{
    SimChip *c = opaque;

    ksusb_cable_in(&c->u1->usb, buf, size);
}

static void sim_u1_event(void *opaque, QEMUChrEvent event)
{
    SimChip *c = opaque;

    if (event == CHR_EVENT_OPENED) {
        ksusb_opened(&c->u1->usb);
    }
}

static void sim_u1_usb_up(void *opaque)
{
    SimChip *c = opaque;

    ksusb_plug(&c->u1->usb, true);
}

/* the bridge's device as the program in `fw` has it; false (and nothing changed): that program has none */
static bool sim_u1_device(SimChip *c, const uint8_t *fw, size_t len)
{
    static const KsUsbHw usb_hw = { .cable = sim_u1_cable, .rx = sim_u1_usb_rx, .can = sim_u1_can, .program = sim_usb_program };
    KsUsbHw hw = usb_hw;
    KsUsb made;
    char why[200];

    hw.opaque = c;
    if (!ksusb_init(&made, &hw, fw, len, c->mcu->uid, why, sizeof(why)) || !made.bridge) {
        return false;
    }
    /* (the cable's own state - what was last heard from the board's end - stays) */
    made.parser = c->u1->usb.parser;
    c->u1->usb = made;
    return true;
}

static void sim_u1_init(SimChip *c, KsHw *hw)
{
    if (c->board->d->at32[c->board->chip] == AT32_F403A) {
        hw->spi = sim_u1_spi;
    }
}

/* the main chip's USB port, if the machine was given its cable: the device of the firmware in `fw` */
static void sim_u1_usb(SimChip *c, const char *fw, size_t fw_len)
{
    BoardState *s = c->board;

    if (s->d->at32[s->chip] != AT32_F403A || !serial_hd(2)) {
        return;
    }
    c->u1 = g_new0(SimU1, 1);
    if (!sim_u1_device(c, (const uint8_t *)fw, fw_len)) {
        warn_report("simulated chip \"%s\": no USB-to-CAN bridge found in %s: nothing on its USB port", s->d->mcu_name[s->chip], s->sim_fw);
        g_clear_pointer(&c->u1, g_free);
        return;
    }
    c->u1->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sim_u1_usb_up, c);
    qemu_chr_fe_init(&c->u1->chr, serial_hd(2), &error_fatal);
    qemu_chr_fe_set_handlers(&c->u1->chr, sim_u1_can_receive, sim_u1_receive, sim_u1_event, NULL, c, NULL, true);
}

/* the chip is reset: its USB device leaves the bus and comes back once the firmware has started, as the program it has now makes it */
static void sim_u1_restart(SimChip *c)
{
    const char *flash = c->mcu->boot_flash_path;
    g_autofree char *fw = NULL;
    gsize len;

    if (!c->u1) {
        return;
    }
    ksusb_plug(&c->u1->usb, false);
    if ((flash && g_file_get_contents(flash, &fw, &len, NULL)) || g_file_get_contents(c->board->sim_fw, &fw, &len, NULL)) {
        sim_u1_device(c, (const uint8_t *)fw, len);
    }
    timer_mod(c->u1->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + SIM_USB_START_NS);
}
