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
    int pct;                            /* host_accel_pace(): the factor asked for, % (0: none) */
    int quiet;                          /* ... milliseconds in a row with the queue short */
    int peak;
    int64_t since;
    uint32_t bytes, bytes_seen;         /* ... bytes the computer has clocked through it, and at the last look */
} HostAccel;

/*
 * The computer reads the accelerometer too slowly for its rate (host_accel_pace(), each millisecond).
 *
 * On the Nebula Pad Klipper's Linux process reads the ADXL345 through SPI that the kernel works by
 * hand, bit by bit (spi-gpio).  The real pad's 1.2 GHz cores do that fast enough for 3200
 * measurements a second; the emulated one, where every pin change is a device access, about 1400
 * a second (seen 2026-12-11: one read of a measurement 0.7-0.9 ms).  Its queue then stays full,
 * measurements are lost, and Klipper's process on the pad is busy reading all the time: it stopped
 * answering ("Lost communication with MCU 'rpi'"), and ACCELEROMETER_QUERY found nothing.  So, as
 * for a chip's emulator falling behind (lag_tick()), time passes slower for all the printer's
 * emulators while the queue keeps filling - more of the host's time for each of the printer's
 * milliseconds - and faster again once it stays short.  Klipper sees none of it: all its clocks
 * slow as one.  Asked through the shared clock as this pseudo-chip's own request
 * (cpu_clock_ask_slow(HOST_CHIP)); at most SCRIBBLER_LAG_SLOW times (20).
 *   A queue of HOST_PACE_HIGH or more at a millisecond's look, the computer having read the chip since
 * the last: 5 % slower (from 1); HOST_PACE_LOW or less for 10 ms running: 2 % faster.  Not read at all
 * is not reading too slowly but a stall - of the computer, or of the emulator that keeps the chip,
 * which a simulated chip's model keeps busy at times: slowing for that ran to 20 on the CR-10 SE and
 * helped nothing.  Not measuring: at once back to none.  A Raspberry Pi's
 * hardware SPI keeps up, and its queue never fills that far.  SCRIBBLER_HOST_ACCEL_PACE=0: never.
 */
#define HOST_PACE_HIGH  20
#define HOST_PACE_LOW   8

/* the measurements due by now, each as at its own time (accel_next()): before the chip is read, and before it is looked at */
static void host_accel_catch_up(HostAccel *h)
{
    Accel *a = h->a;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int n;

    for (n = 0; n < 4096 && a->timer && timer_pending(a->timer) && a->next_at <= now; n++) {
        accel_sample(a);
    }
}

static void host_accel_pace(HostAccel *h)
{
    Accel *a = h->a;
    int max_pct = slow_factor_pct("LAG_SLOW", 2000), was = h->pct;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    static int on = -1;

    if (on < 0) {
        on = !scribbler_getenv("HOST_ACCEL_PACE") || atoi(scribbler_getenv("HOST_ACCEL_PACE"));
    }
    if (!on || !a->timer || !(a->reg[0x2d] & 8)) {
        h->pct = 0;
    } else if (a->count >= HOST_PACE_HIGH && h->bytes != h->bytes_seen) {
        h->pct = MIN(max_pct, MAX(h->pct, 100) * 105 / 100);
        h->quiet = 0;
    } else if (a->count <= HOST_PACE_LOW && h->pct && ++h->quiet >= 10) {
        h->pct = h->pct * 98 / 100 <= 100 ? 0 : h->pct * 98 / 100;
        h->quiet = 0;
    }
    h->bytes_seen = h->bytes;
    if (h->pct == was) {
        return;
    }
    cpu_clock_ask_slow(HOST_CHIP, h->pct);
    if (!was) {
        h->since = now;
        h->peak = 0;
    }
    h->peak = MAX(h->peak, h->pct);
    if (!h->pct) {
        fprintf(stderr, "accelerometer %s on the computer at %.3f s: read too slowly for its rate; time passed at down to "
                "1/%.3g for %.2f s\n", accel_kind(a), now / 1e9, h->peak / 100.0, (now - h->since) / 1e9);
    }
}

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
    host_accel_catch_up(h);
    host_accel_pace(h);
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
    HostAccel *h = opaque;
    Accel *a = h->a;

    h->bytes++;
    return a->selected ? accel_spi_byte(a, out) : 0xff;
}

/*
 * ---- an accelerometer on the computer's SPI that the computer's emulator cannot have: the Nebula Pad's ----
 *
 * The Nebula Pad's ADXL345 hangs on SPI that the pad's Linux works by hand (spi-gpio, spidev2.0;
 * its select PE21: "host:gpio149").  The pad's emulator is qemu-system-mipsel, without this
 * file's code; so the emulator of the printer's first chip (chip 0, emulated or simulated) keeps
 * the accelerometer - a HostAccel as the Pi's, made by pb_host_accel_new() - and the pad's
 * emulator (../mips/x2000_spi_pins.c) passes it what goes over the bus through the file
 * ../misc/scribbler_host_spi.h describes.  It is served when the pad's emulator says so
 * (HostSpi.wanted): told through this emulator's pipe or port (board_look()), and looked at each
 * millisecond of the host's time besides.  The steps are taken HOST_ACCEL_LATE_NS behind, as on
 * the Pi (this emulator is the one that steps X and Y on the Nebula Pad's printers, or its
 * neighbour's history is a few milliseconds behind at most).
 */
#include "../misc/scribbler_host_spi.h"

typedef struct HostSpiServer {
    BoardState *s;                      /* the chip's own emulator */
    HostSpi *m;
    QEMUTimer *look;
    bool made;
    int gpio[HOST_SPI_DEVICES];
    HostAccel *dev[HOST_SPI_DEVICES];
} HostSpiServer;

static HostSpiServer *host_spi;

/* reading on from where the device is, the next byte's register is read now: only where that changes nothing */
static bool host_spi_ahead_ok(const Accel *a)
{
    int next;

    if (!a->selected || !a->read || a->nbyte == 0 || a->d->lis2dw || a->d->lsm6dso) {
        return false;
    }
    next = a->multi ? (a->addr + 1) & 0x3f : a->addr;
    return next != 0x32;                /* (reading the first data register takes a measurement from the queue) */
}

static void host_spi_make(HostSpiServer *h)
{
    const BoardDesc *d = h->s->d;
    int i, n = 0;

    h->made = true;
    for (i = 0; i < NACCEL && n < HOST_SPI_DEVICES; i++) {
        int gpio = d->accel[i].cs & 0xff;

        if (d->accel[i].cs == NOPIN || d->accel[i].cs >> 8 != HOST_CHIP) {
            continue;
        }
        h->dev[n] = pb_host_accel_new(h->s->desc_path, h->s->world_path, gpio);
        if (h->dev[n]) {
            h->gpio[n] = gpio;
            qatomic_set(&h->m->gpio[n], gpio + 1);
            info_report("accelerometer on the computer's SPI (select GPIO %d): served by this chip's emulator", gpio);
            n++;
        }
    }
}

static void host_spi_serve(void)
{
    HostSpiServer *h = host_spi;
    HostSpi *m;
    uint32_t tail, head;

    if (!h) {
        return;
    }
    m = h->m;
    if (!h->made) {
        if (!qatomic_read(&m->wanted)) {
            return;
        }
        host_spi_make(h);
    }
    tail = qatomic_read(&m->tail);
    head = qatomic_load_acquire(&m->head);
    if (head - tail > HOST_SPI_SLOTS) {         /* (a file from before: nothing in it is waited for) */
        tail = head;
    }
    for (; tail != head; tail++) {
        HostSpiSlot *sl = &m->slot[tail % HOST_SPI_SLOTS];
        HostAccel *dev = NULL;
        int i, n = MIN(sl->n, HOST_SPI_BYTES);

        for (i = 0; i < HOST_SPI_DEVICES; i++) {
            if (h->dev[i] && h->gpio[i] == sl->gpio) {
                dev = h->dev[i];
            }
        }
        if (dev) {
            host_accel_catch_up(dev);
        }
        switch (sl->op & ~HSPI_MORE) {
        case HSPI_BYTES:
            if (dev && !dev->a->selected) {
                pb_host_accel_select(dev, true);
            }
            for (i = 0; i < n; i++) {
                sl->out[i] = dev ? pb_host_accel_byte(dev, sl->in[i]) : 0xff;
            }
            while (dev && (sl->op & HSPI_MORE) && n < HOST_SPI_BYTES && host_spi_ahead_ok(dev->a)) {
                sl->out[n++] = accel_spi_byte(dev->a, 0);
                dev->bytes++;
            }
            sl->got = n;
            break;
        case HSPI_END:
            if (dev) {
                pb_host_accel_select(dev, false);
            }
            break;
        }
        qatomic_store_release(&m->tail, tail + 1);
    }
}

static void host_spi_look(void *opaque)
{
    HostSpiServer *h = opaque;

    qatomic_set(&h->m->server_beat, g_get_real_time());
    host_spi_serve();
    timer_mod(h->look, qemu_clock_get_ns(QEMU_CLOCK_REALTIME) + SCALE_MS);
}

/* chip 0's emulator, where the description has an accelerometer on the computer (after its pipe or port is made) */
static void host_spi_start(BoardState *s)
{
    HostSpiServer *h;
    HostSpi *m;
    int i;

    if (s->chip != 0 || !s->world_path || host_spi) {
        return;
    }
    for (i = 0; i < NACCEL && (s->d->accel[i].cs == NOPIN || s->d->accel[i].cs >> 8 != HOST_CHIP); i++) {
    }
    if (i == NACCEL) {
        return;
    }
    m = cpu_clock_share_file(HOST_SPI_FILE, sizeof(HostSpi));
    if (!m) {
        warn_report("cannot share %s: an accelerometer on the computer's own SPI is not served", HOST_SPI_FILE);
        return;
    }
    qatomic_set(&m->version, HOST_SPI_VERSION);
    qatomic_set(&m->tail, qatomic_read(&m->head));     /* (what a board left before this start is not answered) */
    for (i = 0; i < HOST_SPI_DEVICES; i++) {
        qatomic_set(&m->gpio[i], 0);
    }
    qatomic_set(&m->server_chip, s->chip);
    qatomic_set(&m->server_port, notify_by_port() ? s->w->notify_port[s->chip] : 0);
    h = g_new0(HostSpiServer, 1);
    h->s = s;
    h->m = m;
    h->look = timer_new_ns(QEMU_CLOCK_REALTIME, host_spi_look, h);
    host_spi = h;
    host_spi_look(h);
}
