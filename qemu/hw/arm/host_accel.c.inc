/*
 * ---- an accelerometer on the printer's computer (included at the end of printer_boards.c) ----
 *
 * Klipper's Linux process ([mcu rpi], klipper_mcu) reads an ADXL345 wired to the computer's own
 * SPI: a Raspberry Pi's SPI0 with its select on CE0, GPIO8 ([adxl345] cs_pin: rpi:None, spi_bus
 * spidev0.0).  The printer's description has it on a pin of the computer ("host:gpio8": HOST_CHIP),
 * which no chip's emulator runs.  The computer's emulator (raspi3b_scribbler.c) makes it here with
 * the Accel code the chips' emulators use - its registers, its queue, its noise, the modes of what it
 * rides on followed through X's and Y's steps - in a BoardState of its own on the printer's World
 * (the shared clock, the steps' histories), as an accelerometer on a chip that does not step X and
 * Y (follow_now()).  The computer's emulator finds the shared clock's start for itself each
 * millisecond (clock_epoch_look(), lag_tick() in a chip's emulator).
 *
 * One thing differs: it does not wait for the stepping chip's emulator (follow_sync()).  Its
 * measurements are made by a timer of the computer emulator's main loop, which then holds the lock
 * that each of the computer's processors needs for every device it touches - the SPI controller
 * Klipper reads the chip through, the USB host controller the printer's boards are on, the
 * Ethernet.  A wait of up to XYH_SYNC_MAX_NS (20 ms) there stops the whole computer for that long,
 * Klipper and its line to the boards with it.  So it takes the steps HOST_ACCEL_LATE_NS behind its
 * own time: the computer's emulator keeps the host's time (slowed as the clock file says), the
 * chips' emulators keep within a few milliseconds of it, so the steps are written by then; a step
 * written later still is taken at once when it comes (follow_advance()), never lost.  To the
 * sensor the head moves that much later than on the printer: a constant delay, which a spectrum
 * (TEST_RESONANCES, SHAPER_CALIBRATE) does not see.  When measuring stops the emulator's stderr
 * says how many measurements came before the steps were written, and by how much.
 *   ResFollow's sync_ counts here: sync_n the measurements, sync_gave those that came early,
 * sync_ns and sync_most how early in all and at most.
 */

typedef struct HostAccel {
    BoardState *s;
    Accel *a;
    QEMUTimer *look;
} HostAccel;

static void host_follow_short(ResFollow *a, int64_t t)
{
    int64_t early = follow_short(a->board->w, t);

    a->sync_n++;
    if (early) {
        a->sync_gave++;
        a->sync_ns += early;
        a->sync_most = MAX(a->sync_most, early);
    }
}

static void host_accel_said(Accel *a, const char *why)
{
    ResFollow *f = &a->f;
    double span = (get_clock() - f->sync_since) / 1e9;

    fprintf(stderr, "accelerometer %s on the computer at %.3f s: %s after %.2f s of measuring; it takes the steps %.1f ms "
            "late; %u of %u measurements came before the motors' chip had written its steps (by %.2f ms on average, "
            "at most %.2f ms)\n", accel_kind(a), qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1e9, why, span,
            HOST_ACCEL_LATE_NS / 1e6, f->sync_gave, f->sync_n, f->sync_gave ? f->sync_ns / 1e6 / f->sync_gave : 0.0,
            f->sync_most / 1e6);
    f->sync_since = 0;
}

static void host_accel_look(void *opaque)
{
    HostAccel *h = opaque;

    clock_epoch_look();
    timer_mod(h->look, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + SCALE_MS);
}

/*
 * The accelerometer the description has on the computer's GPIO "gpio" (its select line), on the
 * printer's World in "world_path"; NULL where the description has none there (or cannot be read).
 */
void *pb_host_accel_new(const char *desc_path, const char *world_path, int gpio);
void *pb_host_accel_new(const char *desc_path, const char *world_path, int gpio)
{
    g_autofree char *text = NULL;
    g_autofree char *want = g_strdup_printf("\"host:gpio%d\"", gpio);
    const BoardDesc *d;
    BoardState *s;
    HostAccel *h;
    int cs = P(HOST_CHIP, 'A' + gpio / 16, gpio % 16), i;

    /* (only a description that has it is read: one that does not need not be the chips' kind of description at all) */
    if (!desc_path || !world_path || !g_file_get_contents(desc_path, &text, NULL, NULL) || !strstr(text, want)) {
        return NULL;
    }
    d = desc_load(desc_path);
    for (i = 0; i < NACCEL && d->accel[i].cs != cs; i++) {
    }
    if (i == NACCEL) {
        return NULL;
    }
    s = g_new0(BoardState, 1);
    s->d = d;
    s->chip = HOST_CHIP;
    s->desc_path = g_strdup(desc_path);
    s->world_path = g_strdup(world_path);
    s->w = cpu_clock_share_file(world_path, sizeof(World));
    if (!s->w) {
        error_report("host accelerometer: cannot share %s", world_path);
        return NULL;
    }
    s->room = 24;
    memcpy(s->axis, d->axis, sizeof(s->axis));
    accel_setup(s, i);
    h = g_new0(HostAccel, 1);
    h->s = s;
    h->a = &s->accel[i];
    h->look = timer_new_ns(QEMU_CLOCK_VIRTUAL, host_accel_look, h);
    timer_mod(h->look, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + SCALE_MS);
    return h;
}

/*
 * The select line as the computer drives it (low: selected), as accel_pin() takes a chip's.  The
 * chip is powered from the computer's 3.3 V, which a restart of the computer does not cut: nothing
 * of it is reset with the computer.
 */
void pb_host_accel_select(void *opaque, bool selected);
void pb_host_accel_select(void *opaque, bool selected)
{
    Accel *a = ((HostAccel *)opaque)->a;

    a->selected = selected;
    a->nbit = a->nbyte = 0;
    a->out = 0;
    a->taking = false;
    a->cur_log = false;
}

/* a byte the SPI controller sends while it is selected, and the one that comes back with it */
uint8_t pb_host_accel_byte(void *opaque, uint8_t out);
uint8_t pb_host_accel_byte(void *opaque, uint8_t out)
{
    Accel *a = ((HostAccel *)opaque)->a;

    return a->selected ? accel_spi_byte(a, out) : 0xff;
}
