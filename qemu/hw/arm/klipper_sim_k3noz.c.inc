/*
 * The Creality K3's tool head chip (a GD32F303 with Creality's firmware, its files "noz1_..."):
 * its LSM6DSOE accelerometer and gyroscope, and the recording of the knock its homing of X and Y
 * by the frame measures ("IMU homing").  Included by klipper_sim.c.inc; no QEMU in it.  Its
 * transparent_send with a sequence number is in klipper_sim_transparent.c.inc; the rest of what
 * Klipper asks of the chip is Klipper's own (klipper_sim.c.inc) or Creality's of the K1 family.
 *
 * Written from what the firmware's code does (noz1_100_G30-noz1_110_000, read as data and never
 * run; the addresses below are where it is in that file, loaded at 0x08003000) in our own words,
 * and checked against the emulated chip's recorded lines.  Klipper's side is Creality's
 * klippy/extras/lsm6dsoe.py and imu_home_collision_wrapper.py.  The sensor itself is the board's
 * (KsHw.spi, the select line PA4): the very model the emulated firmware reads, every transfer the
 * firmware makes made here too.
 *
 * The sensor read for Klipper [0x08005bdc, 0x08005a08, the main loop at 0x080092c8]:
 *   config_lsm6dsoe oid spi_oid      the sensor on that SPI oid (not one: "Invalid oid type")
 *   query_lsm6dsoe oid clock rest_ticks
 *       rest_ticks not 0: the counts begin at 0 and at `clock` the sensor's queue is set to
 *         "continuous" (0x0A = 6); from then on, every rest_ticks after the last look, the
 *         firmware takes one word from the queue (0xF8 and seven bytes: its tag, x, y, z) and
 *         asks how many wait (0xBA and two: FIFO_STATUS1, 2).  An accelerometer word (tag >> 3 =
 *         2) goes to one buffer of five, a gyroscope word (1) to another, any other is dropped;
 *         when both hold five, they go out as one lsm6dsoe_data, packed as below, and buffered
 *         is 0 again - else every word read adds 4 to it.  STATUS2's bit 6 (words were lost)
 *         adds one to limit_count.  While STATUS1 - the low eight bits of the count - is above 0
 *         (above 9 just after a lsm6dsoe_data) the next word is taken at once; else a rest.
 *       rest_ticks 0, the end: one more word taken as above; the queue off (0x0A = 0, which
 *         empties it); the count asked; if buffered is not 0, that many bytes of the buffer the
 *         last lsm6dsoe_data was packed in go out as one more (after each homing the emulated
 *         chip sends "data=00000000": one word read, nothing packed yet); then lsm6dsoe_status
 *         with buffered 0.
 *   query_lsm6dsoe_status oid        the count asked; lsm6dsoe_status: clock (before the transfer),
 *       query_ticks (its length), next_sequence, buffered, fifo (STATUS1), limit_count.
 *   A lsm6dsoe_data is five values of each axis of the accelerometer, then of the gyroscope
 *   [0x08004b8c]: each value / 4; for each axis its first value as a 16-bit word that also says
 *   how its four differences from the first are packed, then those - four bytes, or four 10-bit
 *   numbers in five bytes, shifted right by 0 to 5 as the largest needs (lsm6dsoe.py reads it).
 *   (A sixth word of one kind before the fifth of the other: the firmware writes past its
 *   buffer; here the word is dropped.  Bytes past the 45 of its buffer, in the end's last
 *   lsm6dsoe_data: 0 here.  Neither comes up with Klipper's two sensors at one rate.)
 *
 * The recording of a homing [0x08003848, 0x08007810, 0x08007760, the pin's interrupt 0x08003ea0,
 * the main loop at 0x08009060, 0x08005720]:
 *   set_lsm6dsoe_home_fifo_hold oid hold     hold on: the reader above takes nothing (its timer
 *       still runs); ack_lsm6dsoe_home_fifo_hold with hold as 0 or 1.  One for the chip.
 *   start_imu_home_gpio oid lsm6dsoe_oid swap_pin pull_up    prints "lxk-0004"; the pin an input
 *       (pull_up), its level kept; both its edges watched from now (the mainboard's PB4 drives
 *       it: klipper_sim_k3.c.inc, or the emulated mainboard); ack_imu_home_gpio active 1.  A pin
 *       that is not number 10 to 15 of its port: "imu_home swap pin must be PA10-PA15".
 *   An edge, as the firmware's interrupt reads the pin then:
 *     low after high = START: a session more; the ring of 256 measurements, its count, the
 *       sample index, the number drained, the buffers of five, "valid", sequence and limit_count
 *       0; hold on; the reader's rest 1.2 ms (144057 ticks; it takes nothing while held);
 *       report_lsm6dsoe_home_event type 1, sample_index 0, flags (as below).
 *     high after low = END, at once: the reader stopped, 0x09 = 0 written (the sensor queues
 *       nothing more: what it holds is the recording), hold off.  Then the queue is drained,
 *       twelve words a turn of the main loop (each: the count asked, the word, the count
 *       again): each accelerometer word into the ring, which keeps the last 256; a loss counted.
 *       When the count reads 0: fifo_drain_count (accelerometer words), stream_count (the
 *       ring's), valid; sample_index the ring's count less 1; report_lsm6dsoe_home_event type 2,
 *       and the pin driven high.
 *   The reports: session_id, event_type, mcu_clock (the clock then), sample_index, flags (bit 0:
 *       limit_count not 0, bit 1: hold).
 *   stop_imu_home_gpio oid           not started: ack active 0 with this oid; another oid: "Invalid
 *       stop_imu_home_gpio oid"; else the edges no longer watched, ack active 0.  The pin as it is.
 *   query_lsm6dsoe_home_stream_count oid      its count.
 *   query_lsm6dsoe_home_stream_block oid idx count axis   up to 10 (and up to what the ring has
 *       from idx) values of the chip's axis 0, 1, 2 (x, y, z), the rest 0; err 1, none, for an
 *       idx past the count or an axis past 2.
 *   query_lsm6dsoe_home_stream_sample oid idx  the three values (err 1 and 0s past the count).
 *   query_lsm6dsoe_home_fifo_stats oid        valid, fifo_drain_count, stream_count.
 *   restore_imu_home_regs oid data   each register/value pair written (no read-back); ack count
 *       = pairs.  An odd length: "restore_imu_home_regs data length must be even".
 *   lsm6dsoe_home_event oid event_type   (Klipper does not send it) type 1: a session more; a
 *       report of that type; 2 or 3 drive the pin high.
 *   The oids of the gpio part are not looked up (the firmware keeps one of it); the queries of
 *   the ring answer for any oid.
 *
 * Times: the firmware's software SPI takes KS_LSM_IN_US a byte read, KS_LSM_OUT_US a byte sent
 * (the emulated chip's query_ticks: 1851 for the three bytes of a count, 1252 for two sent).  The
 * interrupt's two bytes at END are written at the edge itself, here (the firmware: 10 us later).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_LSM_DATA, "lsm6dsoe_data oid=%c sequence=%hu data=%*s");
KS_RESPONSE(KR_LSM_STATUS, "lsm6dsoe_status oid=%c clock=%u query_ticks=%u next_sequence=%hu buffered=%c fifo=%c limit_count=%hu");
KS_RESPONSE(KR_LSM_HOLD, "ack_lsm6dsoe_home_fifo_hold oid=%c hold=%c");
KS_RESPONSE(KR_LSM_RESTORE, "ack_restore_imu_home_regs oid=%c count=%c");
KS_RESPONSE(KR_IMU_GPIO, "ack_imu_home_gpio oid=%c active=%c");
KS_RESPONSE(KR_LSM_EVENT, "report_lsm6dsoe_home_event oid=%c session_id=%u event_type=%c mcu_clock=%u sample_index=%u flags=%hu");
KS_RESPONSE(KR_LSM_COUNT, "lsm6dsoe_home_stream_count oid=%c count=%hu");
KS_RESPONSE(KR_LSM_BLOCK, "lsm6dsoe_home_stream_block oid=%c idx=%hu count=%c err=%c v0=%hi v1=%hi v2=%hi v3=%hi v4=%hi v5=%hi v6=%hi v7=%hi "
                          "v8=%hi v9=%hi");
KS_RESPONSE(KR_LSM_SAMPLE, "lsm6dsoe_home_stream_sample oid=%c err=%c idx=%hu ax=%hi ay=%hi az=%hi");
KS_RESPONSE(KR_LSM_STATS, "lsm6dsoe_home_fifo_stats oid=%c valid=%c fifo_drain_count=%hu stream_count=%hu");

#define KS_LSM_IN_US        5.14        /* a byte of a transfer that is read */
#define KS_LSM_OUT_US       5.22        /* ... that is only sent */
#define KS_LSM_HOME_REST_US (144057 / 120.0)    /* the reader's rest from START on (144057 ticks of its 120 MHz) */
#define KS_LSM_RING         256
#define KS_LSM_BUF          45          /* the firmware's buffer for a lsm6dsoe_data */
#define KS_LSM_DRAIN_TURN   12          /* words drained in a turn of the main loop */

enum { LSM_START = 1, LSM_RUNNING = 2, LSM_DUE = 4 };       /* the reader's flags */

typedef struct KsLsm {
    int spi_oid;
    uint32_t rest_ticks;
    uint16_t sequence, limit_count;
    uint8_t flags, buffered;
    bool ended;                         /* stopped by the end of a query or a recording: no word at once after this one */
    uint8_t data[KS_LSM_BUF];
} KsLsm;

static void ks_lsm_stop(KSim *k, KsObj *o);
KS_KIND(KO_LSM6DSOE, ks_lsm_stop, NULL, sizeof(KsLsm));
#define ks_lsm(o)       ((KsLsm *)(o)->x)

typedef struct KsK3Noz {
    bool have_lxk;                      /* the line start_imu_home_gpio prints is in the dictionary: its number */
    int lxk_id;
    struct {
        uint8_t oid, lsm_oid, level;
        int pin;
        bool active;
    } gpio;
    bool hold;
    uint32_t session, sample_index;
    int16_t ring[KS_LSM_RING][3];
    uint16_t count, first, drained;
    struct {
        uint16_t drained, stream;
        bool valid;
    } stats;
    int16_t acc[3][5], gyr[3][5];       /* the reader's buffers of five, x y z */
    uint8_t nacc, ngyr;
    int end_oid;                        /* the recording drained: its sensor's oid; -1: none */
    KsTimer drain_tm;
} KsK3Noz;

static KsFamily ks_family_k3noz;
#define ks_k3noz(k)     ((KsK3Noz *)KS_STATE(k, k3noz))

static void ks_lsm_stop(KSim *k, KsObj *o)
{
    ks_lsm(o)->flags = 0;
}

/* ---- the sensor's transfers ---- */

/* bytes to and from the sensor of this oid; a select line with nothing there reads 0xff */
static void ks_lsm_xfer(KSim *k, KsObj *o, const uint8_t *out, uint8_t *in, int len)
{
    int s = ks_lsm(o)->spi_oid;
    KsObj *spi = s >= 0 && s < k->noid && k->oid[s] && k->oid[s]->kind == KO_SPI ? k->oid[s] : NULL;

    if (!spi || !ks_spi_do(k, spi, out, in, len)) {
        memset(in, 0xff, len);
    }
}

static void ks_lsm_write(KSim *k, KsObj *o, uint8_t reg, uint8_t value)
{
    uint8_t out[2] = { reg, value }, in[2];

    ks_lsm_xfer(k, o, out, in, 2);
}

/* how many words wait: FIFO_STATUS1, and STATUS2's bits (st2) */
static int ks_lsm_count(KSim *k, KsObj *o, uint8_t *st2)
{
    uint8_t out[3] = { 0xba }, in[3];

    ks_lsm_xfer(k, o, out, in, 3);
    if (st2) {
        *st2 = in[2];
    }
    return in[1] | (in[2] & 3) << 8;
}

/* the oldest word: its tag, and x y z */
static int ks_lsm_word(KSim *k, KsObj *o, int16_t v[3])
{
    uint8_t out[8] = { 0xf8 }, in[8];
    int i;

    ks_lsm_xfer(k, o, out, in, 8);
    for (i = 0; i < 3; i++) {
        v[i] = (int16_t)(in[2 + 2 * i] | in[3 + 2 * i] << 8);
    }
    return in[1] >> 3;
}

/* ---- lsm6dsoe_data ---- */

/* one axis's five values as the firmware packs them: the first in the word out[2 axis], the four differences at out[6 + at] on; at + 4 or 5 */
static int ks_lsm_pack(const int16_t v[5], uint8_t *out, int axis, int at)
{
    static const uint8_t meta_of[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 6 };
    static const uint8_t shift_of[7] = { 0, 0, 1, 2, 3, 4, 5 };
    int16_t s[5], d[4];
    unsigned m = 0, bits = 0;
    int i, meta, shift;
    uint16_t base;
    uint8_t *p = out + 6 + at;

    for (i = 0; i < 5; i++) {
        s[i] = v[i] >> 2;
    }
    for (i = 0; i < 4; i++) {
        d[i] = (int16_t)(s[i + 1] - s[0]);
        m |= (unsigned)abs(d[i]);
    }
    while (m >> bits) {
        bits++;
    }
    meta = meta_of[MIN(bits, 15u)];
    shift = shift_of[meta];
    for (i = 0; i < 4; i++) {
        d[i] >>= shift;
    }
    if (meta > 2) {
        base = 3 << 14 | (meta - 3) << 12 | ((uint16_t)v[0] >> 4 & 0xfff);
    } else {
        base = meta << 14 | ((uint16_t)v[0] >> (shift + 2) & 0x3fff);
    }
    out[2 * axis] = base;
    out[2 * axis + 1] = base >> 8;
    if (!meta) {
        for (i = 0; i < 4; i++) {
            p[i] = d[i];
        }
        return (at + 4) & 0xff;
    } else {
        uint32_t w = (uint32_t)(d[0] & 0x3ff) << 20 | (uint32_t)(d[1] & 0x3ff) << 10 | (d[2] & 0x3ff);

        p[0] = w >> 22;
        p[1] = w >> 14;
        p[2] = w >> 6;
        p[3] = w << 2 | (d[3] >> 8 & 3);
        p[4] = d[3];
        return (at + 5) & 0xff;
    }
}

/* both buffers hold five: one lsm6dsoe_data; its length */
static int ks_lsm_packet(KsK3Noz *c, uint8_t *out)
{
    int a = 0, g = 0, i;
    uint8_t *gyr;

    for (i = 0; i < 3; i++) {
        a = ks_lsm_pack(c->acc[i], out, i, a);
    }
    gyr = out + a + 6;
    for (i = 0; i < 3; i++) {
        g = ks_lsm_pack(c->gyr[i], gyr, i, g);
    }
    return (a + g + 12) & 0xff;
}

static void ks_lsm_send(KSim *k, KsObj *o, int len)
{
    KsLsm *l = ks_lsm(o);
    uint8_t data[256] = { 0 };

    memcpy(data, l->data, MIN(len, KS_LSM_BUF));
    ks_send(k, KR_LSM_DATA, (const int64_t[]){ o->oid, l->sequence, len }, data, len);
    l->sequence++;
    l->buffered = 0;
}

/*
 * The reader's turn [0x08005a08]: nothing while held (the timer again after a rest); else one word and the count.
 * Its next turn: at once, or after a rest, or none (flags without LSM_RUNNING).
 */
static void ks_lsm_read(KSim *k, KsObj *o)
{
    KsK3Noz *c = ks_k3noz(k);
    KsLsm *l = ks_lsm(o);
    uint64_t took;
    int16_t v[3];
    int tag, fifo, past = 0, i;
    uint8_t st2;

    if (c->hold) {
        if (l->flags & LSM_RUNNING) {
            l->flags &= ~LSM_DUE;
            ks_timer_set(k, &o->tm, k->now + l->rest_ticks);
        }
        return;
    }
    tag = ks_lsm_word(k, o, v);
    fifo = ks_lsm_count(k, o, &st2) & 0xff;
    took = ks_us(k, 11 * KS_LSM_IN_US);
    l->buffered += 4;
    if (tag == 2 && c->nacc < 5) {
        for (i = 0; i < 3; i++) {
            c->acc[i][c->nacc] = v[i];
        }
        c->nacc++;
    } else if (tag == 1 && c->ngyr < 5) {
        for (i = 0; i < 3; i++) {
            c->gyr[i][c->ngyr] = v[i];
        }
        c->ngyr++;
    }
    if (c->nacc > 4 && c->ngyr > 4) {
        int len = ks_lsm_packet(c, l->data);

        c->nacc = c->ngyr = 0;
        if (len) {
            l->buffered = len;
            ks_lsm_send(k, o, len);
            past = 9;
        }
    }
    if (st2 & 0x40) {
        l->limit_count++;
    }
    if (fifo > past && !l->ended) {
        ks_timer_set(k, &o->tm, k->now + took);                 /* (LSM_DUE stays: the next is read at once) */
    } else if (l->flags & LSM_RUNNING) {
        l->flags &= ~LSM_DUE;
        ks_timer_set(k, &o->tm, k->now + took + l->rest_ticks);
    }
}

/* the reader's timer: a query's start (the queue made continuous), or a turn */
static void ks_lsm_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsLsm *l = ks_lsm(o);

    l->flags |= LSM_DUE;
    if (l->flags & LSM_START) {
        l->flags = LSM_RUNNING;
        l->ended = false;
        ks_lsm_write(k, o, 0x0a, 0x06);
        ks_timer_set(k, tm, k->now + ks_us(k, 2 * KS_LSM_OUT_US) + l->rest_ticks);
        return;
    }
    ks_lsm_read(k, o);
}

static void ks_config_lsm6dsoe(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_LSM6DSOE);

    if (o && ks_obj(k, a[1], KO_SPI)) {
        o->tm.fn = ks_lsm_event;
        ks_lsm(o)->spi_oid = a[1];
    }
}

static void ks_lsm_status(KSim *k, KsObj *o, uint64_t clock, uint64_t ticks, int fifo, int buffered)
{
    KsLsm *l = ks_lsm(o);

    KS_SEND(k, KR_LSM_STATUS, o->oid, (uint32_t)clock, (uint32_t)ticks, l->sequence, buffered, fifo & 0xff, l->limit_count);
}

static void ks_query_lsm6dsoe(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LSM6DSOE);
    KsLsm *l;
    int fifo;

    if (!o) {
        return;
    }
    l = ks_lsm(o);
    ks_timer_del(k, &o->tm);
    o->tm.fn = ks_lsm_event;
    if (a[2]) {
        l->rest_ticks = a[2];
        l->sequence = l->limit_count = 0;
        l->ended = false;
        l->flags = LSM_START;
        l->buffered = 0;
        /* (a clock in the past: "Timer too close", as with every timer) */
        if (ks_too_close(k, ks_clock64(k, a[1]))) {
            ks_timer_set(k, &o->tm, ks_clock64(k, a[1]));
        }
        return;
    }
    /* the end: a last word, the queue off, the count; what was buffered goes out */
    l->flags = 0;
    l->ended = true;
    ks_lsm_read(k, o);
    ks_lsm_write(k, o, 0x0a, 0x00);
    fifo = ks_lsm_count(k, o, NULL);
    if (l->buffered) {
        ks_lsm_send(k, o, l->buffered);
    }
    ks_lsm_status(k, o, k->now, ks_us(k, 2 * KS_LSM_OUT_US), fifo, 0);
}

static void ks_query_lsm6dsoe_status(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LSM6DSOE);

    if (o) {
        int fifo = ks_lsm_count(k, o, NULL);

        ks_lsm_status(k, o, k->now, ks_us(k, 3 * KS_LSM_IN_US), fifo, ks_lsm(o)->buffered);
    }
}

/* ---- the recording of a homing ---- */

/* report_lsm6dsoe_home_event; an END or ABORT also drives the swap pin high [0x08005720] */
static void ks_lsm_report(KSim *k, int oid, int type)
{
    KsK3Noz *c = ks_k3noz(k);
    KsObj *o = ks_obj(k, oid, KO_LSM6DSOE);

    if (!o) {
        return;
    }
    if ((type == 2 || type == 3) && c->gpio.active) {
        ks_pin_out(k, c->gpio.pin, 1);
    }
    KS_SEND(k, KR_LSM_EVENT, oid, c->session, type, (uint32_t)k->now, c->sample_index, (ks_lsm(o)->limit_count != 0) | c->hold << 1);
}

/* the drain after END, a turn of the main loop at a time [0x08009098]; the last turn reports */
static void ks_lsm_drain(KSim *k, KsTimer *tm)
{
    KsK3Noz *c = ks_k3noz(k);
    KsObj *o = c->end_oid >= 0 && c->end_oid < k->noid && k->oid[c->end_oid] && k->oid[c->end_oid]->kind == KO_LSM6DSOE ? k->oid[c->end_oid] : NULL;
    int words = 0, bytes = 3, oid = c->end_oid;
    uint8_t st2;

    if (!o) {
        c->end_oid = -1;
        return;
    }
    if (ks_lsm_count(k, o, NULL)) {
        while (words < KS_LSM_DRAIN_TURN) {
            int16_t v[3];

            bytes += 3;
            if (!ks_lsm_count(k, o, NULL)) {
                break;
            }
            bytes += 11 + 3;
            words++;
            if (ks_lsm_word(k, o, v) == 2) {
                int16_t *slot;

                ks_lsm_count(k, o, &st2);
                c->drained++;
                if (c->count < KS_LSM_RING) {
                    slot = c->ring[c->count++];
                } else {
                    slot = c->ring[c->first];
                    c->first = (c->first + 1) % KS_LSM_RING;
                }
                memcpy(slot, v, sizeof(c->ring[0]));
                c->sample_index++;
            } else {
                ks_lsm_count(k, o, &st2);
            }
            if (st2 & 0x40) {
                ks_lsm(o)->limit_count++;
            }
        }
        bytes += 3;
        if (ks_lsm_count(k, o, NULL)) {
            ks_timer_set(k, tm, k->now + ks_us(k, bytes * KS_LSM_IN_US));       /* the next turn */
            return;
        }
    }
    /* the queue is empty: the recording's numbers, and the report */
    c->stats.drained = c->drained;
    c->stats.stream = c->count;
    c->stats.valid = true;
    c->nacc = c->ngyr = 0;
    c->drained = 0;
    c->end_oid = -1;
    if (c->count) {
        c->sample_index = c->count - 1;
    }
    /* (the firmware's last look: words that came meanwhile are taken and dropped; none come, the queue is off) */
    while (ks_lsm_count(k, o, &st2)) {
        int16_t v[3];

        ks_lsm_word(k, o, v);
        ks_lsm_count(k, o, &st2);
        if (st2 & 0x40) {
            ks_lsm(o)->limit_count++;
        }
        if (++words > 600) {
            break;
        }
    }
    ks_lsm_report(k, oid, 2);
}

static void ks_k3noz_seen(KSim *k, int pin)
{
    KsK3Noz *c = ks_k3noz(k);
    KsObj *o;
    int level;

    if (!c->gpio.active || pin != c->gpio.pin || k->shutdown) {
        return;
    }
    level = k->hw.pin_in(k->hw.opaque, pin) > 0;
    if (level == c->gpio.level) {
        return;
    }
    c->gpio.level = level;
    o = ks_obj(k, c->gpio.lsm_oid, KO_LSM6DSOE);
    if (!o) {
        return;
    }
    if (!level) {
        /* START */
        KsLsm *l = ks_lsm(o);

        c->session++;
        c->count = c->first = c->drained = 0;
        c->sample_index = 0;
        c->nacc = c->ngyr = 0;
        c->stats.valid = false;
        c->hold = true;
        ks_timer_del(k, &o->tm);
        o->tm.fn = ks_lsm_event;
        l->rest_ticks = ks_us(k, KS_LSM_HOME_REST_US);
        l->flags = LSM_RUNNING;
        l->buffered = 0;
        l->sequence = l->limit_count = 0;
        l->ended = false;
        ks_timer_set(k, &o->tm, k->now + l->rest_ticks);
        ks_lsm_report(k, o->oid, 1);
        return;
    }
    /* END: the reader stopped, the sensor queues nothing more, the drain begins */
    ks_timer_del(k, &o->tm);
    ks_lsm_write(k, o, 0x09, 0x00);
    ks_lsm(o)->flags = 0;
    ks_lsm(o)->ended = true;
    c->hold = false;
    c->end_oid = o->oid;
    ks_timer_set(k, &c->drain_tm, k->now + ks_us(k, 2 * KS_LSM_OUT_US));
}

static void ks_set_lsm_hold(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Noz *c = ks_k3noz(k);

    if (ks_obj(k, a[0], KO_LSM6DSOE)) {
        c->hold = a[1] != 0;
        KS_SEND(k, KR_LSM_HOLD, a[0], c->hold);
    }
}

static void ks_start_imu_gpio(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Noz *c = ks_k3noz(k);

    if (c->have_lxk) {
        uint8_t m[8];

        ks_send_block(k, m, ks_put_vlq(m, c->lxk_id));
    }
    c->gpio.oid = a[0];
    c->gpio.lsm_oid = a[1];
    c->gpio.pin = a[2];
    k->hw.pin_input(k->hw.opaque, c->gpio.pin, a[3] > 0);
    c->gpio.level = k->hw.pin_in(k->hw.opaque, c->gpio.pin) > 0;
    c->gpio.active = true;
    ks_pin_watch(k, c->gpio.pin, true);
    if ((c->gpio.pin & 15) < 10) {
        ks_shutdown(k, "imu_home swap pin must be PA10-PA15");
        return;
    }
    KS_SEND(k, KR_IMU_GPIO, c->gpio.oid, 1);
}

static void ks_stop_imu_gpio(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Noz *c = ks_k3noz(k);

    if (!c->gpio.active) {
        KS_SEND(k, KR_IMU_GPIO, a[0], 0);
        return;
    }
    if (a[0] != c->gpio.oid) {
        ks_shutdown(k, "Invalid stop_imu_home_gpio oid");
        return;
    }
    c->gpio.active = false;
    ks_pin_watch(k, c->gpio.pin, false);
    KS_SEND(k, KR_IMU_GPIO, c->gpio.oid, 0);
}

static void ks_lsm_home_event(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Noz *c = ks_k3noz(k);

    if (a[1] == 1) {
        c->session++;
    }
    ks_lsm_report(k, a[0], a[1]);
}

static void ks_lsm_stream_count(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_SEND(k, KR_LSM_COUNT, a[0], ks_k3noz(k)->count);
}

/* the ring's i-th measurement from its oldest */
static const int16_t *ks_lsm_ring_at(KsK3Noz *c, unsigned i)
{
    return c->ring[c->count >= KS_LSM_RING ? (c->first + i) % KS_LSM_RING : i];
}

static void ks_lsm_stream_block(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Noz *c = ks_k3noz(k);
    unsigned idx = (uint16_t)a[1], n = MIN((unsigned)a[2], 10u), axis = a[3], i;
    int64_t v[14] = { a[0], (uint16_t)a[1] };

    if (c->count <= idx || axis > 2) {
        v[3] = 1;
    } else {
        n = MIN(n, c->count - idx);
        v[2] = n;
        for (i = 0; i < n; i++) {
            v[4 + i] = ks_lsm_ring_at(c, idx + i)[axis];
        }
    }
    ks_send(k, KR_LSM_BLOCK, v, NULL, 0);
}

static void ks_lsm_stream_sample(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Noz *c = ks_k3noz(k);
    unsigned idx = (uint16_t)a[1];

    if (idx >= c->count) {
        KS_SEND(k, KR_LSM_SAMPLE, a[0], 1, idx, 0, 0, 0);
    } else {
        const int16_t *s = ks_lsm_ring_at(c, idx);

        KS_SEND(k, KR_LSM_SAMPLE, a[0], 0, idx, s[0], s[1], s[2]);
    }
}

static void ks_lsm_fifo_stats(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Noz *c = ks_k3noz(k);

    KS_SEND(k, KR_LSM_STATS, a[0], c->stats.valid, c->stats.drained, c->stats.stream);
}

static void ks_restore_imu_regs(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LSM6DSOE);
    int i;

    if (!o) {
        return;
    }
    if (dlen & 1) {
        ks_shutdown(k, "restore_imu_home_regs data length must be even");
        return;
    }
    for (i = 0; i + 1 < dlen; i += 2) {
        ks_lsm_write(k, o, data[i], data[i + 1]);
    }
    KS_SEND(k, KR_LSM_RESTORE, a[0], dlen / 2);
}

/* ---- the family ---- */

static void ks_k3noz_dict(KSim *k, int depth, char key[4][KS_JSON_TEXT], int index, const char *text, bool is_string)
{
    if (depth == 2 && !strcmp(key[0], "output") && !strcmp(key[1], "lxk-0004") && !is_string) {
        ks_k3noz(k)->have_lxk = true;
        ks_k3noz(k)->lxk_id = atoi(text);
    }
}

static void ks_k3noz_init(KSim *k)
{
    KsK3Noz *c = ks_k3noz(k);

    c->drain_tm.fn = ks_lsm_drain;
    c->end_oid = -1;
}

static void ks_k3noz_start(KSim *k)
{
    KsK3Noz *c = ks_k3noz(k);
    bool have = c->have_lxk;
    int lxk = c->lxk_id;

    memset(c, 0, sizeof(*c));
    c->have_lxk = have;
    c->lxk_id = lxk;
    ks_k3noz_init(k);
}

static void ks_k3noz_shutdown(KSim *k)
{
    ks_timer_del(k, &ks_k3noz(k)->drain_tm);
    ks_k3noz(k)->end_oid = -1;
}

static KsRsp *const ks_k3noz_rsps[] = { KR_LSM_DATA, KR_LSM_STATUS, KR_LSM_HOLD, KR_LSM_RESTORE, KR_IMU_GPIO, KR_LSM_EVENT, KR_LSM_COUNT,
                                         KR_LSM_BLOCK, KR_LSM_SAMPLE, KR_LSM_STATS, NULL };

static const KsCmd ks_k3noz_cmds[] = {
    { "config_lsm6dsoe oid=%c spi_oid=%c", ks_config_lsm6dsoe },
    { "query_lsm6dsoe oid=%c clock=%u rest_ticks=%u", ks_query_lsm6dsoe },
    { "query_lsm6dsoe_status oid=%c", ks_query_lsm6dsoe_status },
    { "set_lsm6dsoe_home_fifo_hold oid=%c hold=%c", ks_set_lsm_hold },
    { "start_imu_home_gpio oid=%c lsm6dsoe_oid=%c swap_pin=%u pull_up=%c", ks_start_imu_gpio },
    { "stop_imu_home_gpio oid=%c", ks_stop_imu_gpio },
    { "lsm6dsoe_home_event oid=%c event_type=%c", ks_lsm_home_event },
    { "query_lsm6dsoe_home_stream_count oid=%c", ks_lsm_stream_count },
    { "query_lsm6dsoe_home_stream_block oid=%c idx=%hu count=%c axis=%c", ks_lsm_stream_block },
    { "query_lsm6dsoe_home_stream_sample oid=%c idx=%hu", ks_lsm_stream_sample },
    { "query_lsm6dsoe_home_fifo_stats oid=%c", ks_lsm_fifo_stats },
    { "restore_imu_home_regs oid=%c data=%*s", ks_restore_imu_regs },
    { NULL }
};

KSIM_REGISTER(k3noz, ks_k3noz_cmds, ks_k3noz_rsps, ks_k3noz_init, .state_size = sizeof(KsK3Noz), .dict = ks_k3noz_dict,
              .start = ks_k3noz_start, .shutdown = ks_k3noz_shutdown, .seen = ks_k3noz_seen);
