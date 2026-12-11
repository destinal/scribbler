/*
 * The Nebula Pad's accelerometer bus: SPI that the pad's Linux works by hand on four pins.
 *
 * Creality's device tree for the pad has a "spi-gpio" bus (spi2): SCK PE16, MOSI PE17, MISO PE18,
 * its one select PE21, and on it a spidev, /dev/spidev2.0.  On it hangs an ADXL345 on a cable,
 * which the owner puts on the tool head and then on the bed for the screen's vibration test
 * (display-server's "Installation of an extruder sensor" ... "Installation of hotbed sensor"; the
 * pictures UIResource/Pub/sensor_setup.png, hotend_sensor.png, bed_sensor.png).  Klipper's Linux
 * process reads it ([mcu rpi], [adxl345] spi_bus: spidev2.0: the KE's printer.cfg, the CR-10
 * SE's [adxl345 y]), and so does Creality's factory test, /usr/bin/gsensor_test.
 *
 * The kernel (4.4) drives the pins with gpio_set_value() and reads MISO with gpio_get_value():
 * SPI mode 3 as Klipper asks for it - the clock high at rest, the device's bit out at each falling
 * edge, read before the rising one.  The select is low while selected (the flags of the tree's
 * GPIO specifiers are not looked at by that kernel's spi-gpio).
 *
 * The accelerometer itself is the chips' emulator's (printer_boards.c, host_accel.c.inc): only
 * there is the model of the motion it feels.  Bytes go to it and back through the file
 * ../misc/scribbler_host_spi.h describes.  The bits are put together here; a byte the device
 * sends back is waited for only when Linux reads the MISO pin and it has not come yet, with the
 * big lock let go meanwhile.  Where no emulator serves the device (an older printer
 * description, a chip's emulator not running) nothing is on the bus: MISO reads 0, as before.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qemu/sockets.h"
#include "qemu/atomic.h"
#include "system/cpu-timers.h"
#include "hw/core/irq.h"
#include "x2000.h"
#include "../misc/scribbler_host_spi.h"

#define SPI_WAIT_US         50000   /* the server's answer, at most; then the device counts as gone for a second */
#define SPI_SPIN_US         30      /* ... looked at without sleeping for this long first */
#define SPI_ALIVE_US        1000000 /* the server looks each millisecond: a beat older than this is nobody */

struct X2000SpiPins {
    int sck, mosi, miso, cs;        /* GPIO numbers, all in one port */
    HostSpi *m;                     /* the file shared with the server (made at the first select) */
    bool tried;
    uint32_t head;                  /* the slots written */
    bool present;                   /* this transfer: a server answers for the device */
    int64_t gone_until;             /* (g_get_real_time()) it did not answer in time: nothing on the bus until then */
    /* the transfer */
    bool selected, clk;
    int nbit;                       /* bits of the byte coming in */
    uint8_t in;
    int k;                          /* its bytes so far */
    bool read;                      /* the first byte's top bit: a read */
    uint8_t w[HOST_SPI_BYTES];      /* a write's bytes not passed on yet */
    int wn;
    /* what the device sends */
    uint8_t q[HOST_SPI_BYTES];      /* bytes answered and not yet sent */
    int qh, qn;
    bool waiting;                   /* a request's answer is to come: */
    uint32_t wait_until;            /* ... done when the server's tail reaches this */
    int wait_skip;                  /* ... its first bytes out are not the read's */
    int cur;                        /* the byte going out now; -1: still to come */
    int bit;                        /* ... its bit on the line now (7 .. 0) */
    bool due;                       /* MISO waits for cur */
    bool busy;
    bool in_wait;                   /* waiting for the server, the big lock let go */
    /* telling the server */
    int sock, fifo, fifo_chip;
};

static void spi_tell(X2000SpiPins *p)
{
    int port = qatomic_read(&p->m->server_port), chip = qatomic_read(&p->m->server_chip);

    if (port > 0 && port < 65536) {
        struct sockaddr_in to = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK), .sin_port = htons(port) };

        if (p->sock < 0) {
            p->sock = qemu_socket(AF_INET, SOCK_DGRAM, 0);
        }
        if (p->sock >= 0) {
            sendto(p->sock, "", 1, 0, (struct sockaddr *)&to, sizeof(to));
        }
        return;
    }
#ifndef _WIN32
    if (p->fifo >= 0 && p->fifo_chip != chip) {
        close(p->fifo);
        p->fifo = -1;
    }
    if (p->fifo < 0) {
        g_autofree char *path = g_strdup_printf("world.%d", chip);

        p->fifo = open(path, O_WRONLY | O_NONBLOCK);
        p->fifo_chip = chip;
    }
    if (p->fifo >= 0 && write(p->fifo, "", 1) < 0 && errno != EAGAIN) {
        close(p->fifo);                 /* gone: it looks each millisecond by itself anyway */
        p->fifo = -1;
    }
#endif
}

/* a server looks at the file, and has the device */
static bool spi_served(X2000SpiPins *p)
{
    int64_t now = g_get_real_time();
    int i;

    if (!p->m && !p->tried) {
        p->tried = true;
        p->m = cpu_clock_share_file(HOST_SPI_FILE, sizeof(HostSpi));
        if (!p->m) {
            warn_report("nebula: cannot share %s: the accelerometer on the pad's SPI is not there", HOST_SPI_FILE);
            return false;
        }
        p->head = qatomic_read(&p->m->head);
        qatomic_set(&p->m->wanted, 1);
    }
    if (!p->m || now < p->gone_until || now - qatomic_read(&p->m->server_beat) > SPI_ALIVE_US) {
        return false;
    }
    for (i = 0; i < HOST_SPI_DEVICES; i++) {
        if (qatomic_read(&p->m->gpio[i]) == p->cs + 1) {
            return true;
        }
    }
    return false;
}

/* the server has done the slots up to `until` (a running count); else wait for it, the big lock let go */
static bool spi_wait(X2000SpiPins *p, uint32_t until)
{
    int64_t t0;
    bool locked, done;

    if ((int32_t)(qatomic_load_acquire(&p->m->tail) - until) >= 0) {
        return true;
    }
    t0 = g_get_monotonic_time();
    p->in_wait = true;
    locked = bql_locked();
    if (locked) {
        bql_unlock();
    }
    while (!(done = (int32_t)(qatomic_load_acquire(&p->m->tail) - until) >= 0)) {
        int64_t waited = g_get_monotonic_time() - t0;

        if (waited > SPI_WAIT_US) {
            break;
        }
        if (waited > SPI_SPIN_US) {
            g_usleep(10);
        }
    }
    if (locked) {
        bql_lock();
    }
    p->in_wait = false;
    if (!done) {
        warn_report("nebula: the accelerometer on the pad's SPI did not answer within %d ms (its server, chip %d's emulator, "
                    "is busy or gone): nothing on that bus for a second", SPI_WAIT_US / 1000, qatomic_read(&p->m->server_chip));
        p->gone_until = g_get_real_time() + SPI_ALIVE_US;
        p->present = false;
    }
    return done;
}

/* a request: op, and n bytes in (sent on to the server at once); its number, done when the tail reaches it */
static uint32_t spi_post(X2000SpiPins *p, int op, const uint8_t *in, int n)
{
    HostSpiSlot *sl;

    if ((int32_t)(p->head - qatomic_load_acquire(&p->m->tail)) >= HOST_SPI_SLOTS &&
        !spi_wait(p, p->head - HOST_SPI_SLOTS + 1)) {
        return p->head;
    }
    sl = &p->m->slot[p->head % HOST_SPI_SLOTS];
    sl->op = op;
    sl->n = n;
    sl->got = 0;
    sl->gpio = p->cs;
    if (n) {
        memcpy(sl->in, in, n);
    }
    qatomic_store_release(&p->m->head, p->head + 1);
    p->head++;
    if ((op & ~HSPI_MORE) == HSPI_BYTES) {
        spi_tell(p);
    }
    return p->head;
}

/* a read: the answer of the request under way into the queue of bytes to send (waiting for it if `wait`) */
static void spi_take(X2000SpiPins *p, bool wait)
{
    HostSpiSlot *sl;
    int i;

    if (!p->waiting || (!wait && (int32_t)(qatomic_load_acquire(&p->m->tail) - p->wait_until) < 0)) {
        return;
    }
    p->waiting = false;
    if (!spi_wait(p, p->wait_until)) {
        return;
    }
    sl = &p->m->slot[(p->wait_until - 1) % HOST_SPI_SLOTS];
    p->qh = p->qn = 0;
    for (i = p->wait_skip; i < sl->got && i < HOST_SPI_BYTES; i++) {
        p->q[p->qn++] = sl->out[i];
    }
}

/* ask for the read's next byte (and those after it that can be read ahead) */
static void spi_ask_on(X2000SpiPins *p)
{
    static const uint8_t zero;

    p->wait_until = spi_post(p, HSPI_BYTES | HSPI_MORE, &zero, 1);
    p->wait_skip = 0;
    p->waiting = p->present;
}

static void spi_miso(X2000State *s, X2000SpiPins *p, int level)
{
    p->busy = true;
    qemu_set_irq(s->gpio_in[p->miso], level);
    p->busy = false;
}

/* the byte going out now, as far as it is known: its bit on MISO */
static void spi_show(X2000State *s, X2000SpiPins *p, bool wait)
{
    if (p->cur < 0) {
        if (!p->present) {
            p->cur = 0;
        } else {
            spi_take(p, wait);
            if (p->qh < p->qn) {
                p->cur = p->q[p->qh++];
            } else if (!p->waiting && wait && p->present) {
                spi_ask_on(p);          /* (nothing could be read ahead: the queue's data register, read byte by byte) */
                spi_take(p, true);
                p->cur = p->qh < p->qn ? p->q[p->qh++] : 0;
            } else if (!p->waiting && !wait) {
                spi_ask_on(p);
            }
        }
    }
    if (!p->present && p->cur < 0) {
        p->cur = 0;
    }
    p->due = p->cur < 0;
    if (!p->due) {
        spi_miso(s, p, p->cur >> p->bit & 1);
    }
}

static void spi_byte_in(X2000SpiPins *p)
{
    uint8_t b = p->in;

    if (p->k++ == 0) {
        p->read = b & 0x80;
        if (p->read) {
            if (p->present) {
                p->wait_until = spi_post(p, HSPI_BYTES | HSPI_MORE, &b, 1);
                p->wait_skip = 1;       /* (what came back with the register's own byte: nothing yet) */
                p->waiting = p->present;
            }
            return;
        }
    }
    if (!p->read && p->present) {
        p->w[p->wn++] = b;
        if (p->wn == HOST_SPI_BYTES) {
            spi_post(p, HSPI_BYTES, p->w, p->wn);
            p->wn = 0;
        }
    }
}

static void spi_select(X2000SpiPins *p, bool on, bool clk)
{
    if (on) {
        p->present = spi_served(p);
        p->clk = clk;
        p->nbit = p->k = p->wn = p->qh = p->qn = 0;
        p->read = p->waiting = p->due = false;
        p->cur = 0;
        p->bit = 7;
    } else if (p->present) {
        if (p->wn) {
            spi_post(p, HSPI_BYTES, p->w, p->wn);
        }
        spi_post(p, HSPI_END, NULL, 0);
        p->waiting = p->due = false;
    }
    p->selected = on;
}

void x2000_spi_pins_update(X2000State *s, int port)
{
    X2000SpiPins *p = s->spi_pins;
    X2000Gpio *g = &s->gpio[port];
    uint32_t out = ~g->intr & g->mask & ~g->pat1;
    bool sel, clk;

    if (p->busy || p->in_wait || port != p->cs / 32) {
        return;
    }
    p->busy = true;
    sel = (out >> p->cs % 32 & 1) && !(g->level >> p->cs % 32 & 1);
    clk = g->level >> p->sck % 32 & 1;
    if (sel != p->selected) {
        spi_select(p, sel, clk);
    } else if (sel && clk != p->clk) {
        p->clk = clk;
        p->busy = false;
        if (!clk) {
            /* falling: the device's next bit out (a new byte's first bit: the next byte) */
            if (p->nbit == 0) {
                p->cur = p->k == 0 || !p->read ? 0 : -1;
                p->bit = 7;
            } else {
                p->bit = 7 - p->nbit;
            }
            spi_show(s, p, false);
            return;
        }
        /* rising: the bit in */
        p->in = p->in << 1 | (g->level >> p->mosi % 32 & 1);
        if (++p->nbit == 8) {
            p->nbit = 0;
            spi_byte_in(p);
        }
        return;
    }
    p->busy = false;
}

/* Linux reads the port that MISO is on: a bit whose byte is still to come is waited for */
void x2000_spi_pins_read(X2000State *s, int port)
{
    X2000SpiPins *p = s->spi_pins;

    if (p->busy || p->in_wait || !p->due || port != p->miso / 32) {
        return;
    }
    spi_show(s, p, true);
}

void x2000_spi_pins_init(X2000State *s, int sck, int mosi, int miso, int cs)
{
    X2000SpiPins *p = g_new0(X2000SpiPins, 1);

    assert(sck / 32 == cs / 32 && mosi / 32 == cs / 32 && miso / 32 == cs / 32);
    p->sck = sck;
    p->mosi = mosi;
    p->miso = miso;
    p->cs = cs;
    p->clk = true;
    p->sock = p->fifo = -1;
    s->spi_pins = p;
    spi_served(p);          /* the server makes its devices once it sees the bus wanted: long before Linux asks */
}
