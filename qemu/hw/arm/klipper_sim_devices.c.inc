/*
 * Klipper's own buses and sensors, for a simulated chip (klipper_sim.c.inc): the stepper
 * drivers' serial lines (tmcuart), SPI and the ADXL345 on it, buttons, the counter of edges,
 * light strips.  Nothing here is timed to the step: each is a command answered, or readings
 * taken at their own pace and sent.  What these oids keep is in KsObj's union, with the
 * engine's own.
 *
 * Written from Klipper's protocol documentation and from what the emulated chips say on their
 * lines; no code of Klipper's is in here.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/* the responses this family sends, as the firmware's dictionary has them (the last two: the newer form of a sensor's stream, which other families send too) */
KS_RESPONSE(KR_TMCUART, "tmcuart_response oid=%c read=%*s");
KS_RESPONSE(KR_SPI_TRANSFER, "spi_transfer_response oid=%c response=%*s");
KS_RESPONSE(KR_ADXL_DATA, "adxl345_data oid=%c sequence=%hu data=%*s");
KS_RESPONSE(KR_ADXL_STATUS, "adxl345_status oid=%c clock=%u query_ticks=%u next_sequence=%hu buffered=%c fifo=%c limit_count=%hu");
KS_RESPONSE(KR_BUTTONS_STATE, "buttons_state oid=%c ack_count=%c state=%*s");
KS_RESPONSE(KR_COUNTER_STATE, "counter_state oid=%c next_clock=%u count=%u count_clock=%u");
KS_RESPONSE(KR_NEOPIXEL_RESULT, "neopixel_result oid=%c success=%c");
KS_RESPONSE(KR_BULK_DATA, "sensor_bulk_data oid=%c sequence=%hu data=%*s");
KS_RESPONSE(KR_BULK_STATUS, "sensor_bulk_status oid=%c clock=%u query_ticks=%u next_sequence=%hu buffered=%u possible_overflows=%hu");

static void ks_adxl_stop(KSim *k, KsObj *o)
{
    o->u.adxl.on = false;
}

static void ks_neopixel_free(KsObj *o)
{
    free(o->u.neo.data);
}

KS_KIND(KO_TMCUART, NULL, NULL, 0);
KS_KIND(KO_SPI, NULL, NULL, 0);
KS_KIND(KO_ADXL, ks_adxl_stop, NULL, 0);
KS_KIND(KO_BUTTONS, NULL, NULL, 0);
KS_KIND(KO_COUNTER, NULL, NULL, 0);
KS_KIND(KO_NEOPIXEL, NULL, ks_neopixel_free, 0);

/* ---- stepper drivers' serial lines ---- */

/*
 * Klipper sends a driver's datagram as the line's bits, ten to a byte (a start bit 0, the
 * byte's eight bits lowest first, a stop bit 1), packed lowest bit first into bytes; and
 * wants the answer the same way.
 */
static int ks_tmc_unpack(const uint8_t *in, int len, uint8_t *out)
{
    int n = len * 8 / 10, i, b;

    for (i = 0; i < n; i++) {
        out[i] = 0;
        for (b = 0; b < 8; b++) {
            int bit = i * 10 + 1 + b;

            out[i] |= (in[bit / 8] >> (bit % 8) & 1) << b;
        }
    }
    return n;
}

static int ks_tmc_pack(const uint8_t *in, int n, uint8_t *out)
{
    int len = (n * 10 + 7) / 8, i, b;

    memset(out, 0, len);
    for (i = 0; i < n; i++) {
        for (b = 0; b < 8; b++) {
            int bit = i * 10 + 1 + b;

            out[bit / 8] |= (in[i] >> b & 1) << (bit % 8);
        }
        out[(i * 10 + 9) / 8] |= 1 << ((i * 10 + 9) % 8);
    }
    return len;
}

static void ks_tmc_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;

    ks_send(k, KR_TMCUART, (const int64_t[]){ o->oid, o->u.tmc.answer_len }, o->u.tmc.answer, o->u.tmc.answer_len);
}

static void ks_config_tmcuart(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_TMCUART);

    if (o) {
        o->tm.fn = ks_tmc_event;
        o->u.tmc.rx_pin = a[1];
        o->u.tmc.tx_pin = a[3];
        o->u.tmc.bit_time = a[4];
    }
}

/* a[1] the count of the bytes to write (they are `data`), a[2] how many to read */
static void ks_tmcuart_send(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_TMCUART);
    uint8_t msg[16], ans[8];
    int n, read = a[2];

    if (!o) {
        return;
    }
    if (dlen > 10 || read > 10 || read < 0) {
        ks_shutdown(k, "tmcuart data too large");
        return;
    }
    if (o->tm.at) {
        /* the answer to the one before has not gone out yet: it goes now, this one's in its turn */
        ks_timer_del(k, &o->tm);
        ks_tmc_event(k, &o->tm);
    }
    n = ks_tmc_unpack(data, dlen, msg);
    o->u.tmc.answer_len = 0;
    if (k->hw.tmc(k->hw.opaque, o->u.tmc.tx_pin, o->u.tmc.rx_pin, msg, n, ans) == 8 && read == 10) {
        o->u.tmc.answer_len = ks_tmc_pack(ans, 8, o->u.tmc.answer);
    } else if (read) {
        /* nothing answers: the line stays high */
        memset(o->u.tmc.answer, 0xff, read);
        o->u.tmc.answer_len = read;
    }
    /* the answer when the exchange is over on the wire: the bits out, a pause, the bits in */
    ks_timer_set(k, &o->tm, k->now + (uint64_t)o->u.tmc.bit_time * (dlen * 8 + (read ? read * 8 + 12 : 4)));
}

/* ---- SPI, and the accelerometer on it ---- */

static void ks_config_spi(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_SPI);

    if (o) {
        o->u.spi.cs_pin = a[1];
        ks_pin_out(k, a[1], !a[2]);
    }
}

static void ks_config_spi_without_cs(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_SPI);

    if (o) {
        o->u.spi.cs_pin = -1;
    }
}

static void ks_spi_set_bus(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_obj(k, a[0], KO_SPI);            /* which bus and how fast: the devices are found by their select pins */
}

static bool ks_spi_do(KSim *k, KsObj *spi, const uint8_t *out, uint8_t *in, int len)
{
    if (!k->hw.spi || !k->hw.spi(k->hw.opaque, spi->u.spi.cs_pin, out, in, len)) {
        memset(in, 0xff, len);
        return false;
    }
    return true;
}

static void ks_spi_transfer(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_SPI);
    uint8_t in[KS_BLOCK_MAX];

    if (o) {
        ks_spi_do(k, o, data, in, dlen);
        ks_send(k, KR_SPI_TRANSFER, (const int64_t[]){ a[0], dlen }, in, dlen);
    }
}

static void ks_spi_send(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_SPI);
    uint8_t in[KS_BLOCK_MAX];

    if (o) {
        ks_spi_do(k, o, data, in, dlen);
    }
}

/*
 * An ADXL345 read as Klipper's firmware reads it.  While it measures, the firmware asks the
 * chip for a measurement and its queue's fill (registers 0x32 to 0x39 in one transfer) every
 * rest_ticks, and again at once while more wait; ten measurements, five bytes each, go out as
 * one adxl345_data.  A queue found full (32) counts as a limit event.  The five bytes: X's,
 * Y's and Z's low bytes, then X's high five bits with Z's bits 8 to 10 above them, then Y's
 * high five bits with Z's bits 11 and 12 above.
 */
#define ADXL_POWER_CTL  0x2d
#define ADXL_DATAX0     0x32
#define ADXL_FIFO_STATUS 0x39
#define ADXL_READ       0x80
#define ADXL_MULTI      0x40

static KsObj *ks_adxl_spi(KSim *k, KsObj *o)
{
    KsObj *spi = o->u.adxl.spi_oid < k->noid ? k->oid[o->u.adxl.spi_oid] : NULL;

    return spi && spi->kind == KO_SPI ? spi : NULL;
}

static void ks_adxl_report(KSim *k, KsObj *o)
{
    ks_send(k, ks_have(k, KR_ADXL_DATA) ? KR_ADXL_DATA : KR_BULK_DATA, (const int64_t[]){ o->oid, o->u.adxl.sequence, o->u.adxl.data_count }, o->u.adxl.data, o->u.adxl.data_count);
    o->u.adxl.data_count = 0;
    o->u.adxl.sequence++;
}

/* one measurement taken from the chip; how many it says still wait */
static int ks_adxl_take(KSim *k, KsObj *o)
{
    KsObj *spi = ks_adxl_spi(k, o);
    uint8_t out[9] = { ADXL_DATAX0 | ADXL_READ | ADXL_MULTI }, in[9];
    uint8_t *d = o->u.adxl.data + o->u.adxl.data_count;
    int fifo;

    if (!spi || !ks_spi_do(k, spi, out, in, 9)) {
        memset(in, 0, sizeof(in));
    }
    fifo = in[8] & 0x7f;
    d[0] = in[1];
    d[1] = in[3];
    d[2] = in[5];
    d[3] = (in[2] & 0x1f) | (in[6] << 5);
    d[4] = (in[4] & 0x1f) | ((in[6] << 2) & 0x60);
    o->u.adxl.data_count += 5;
    if (o->u.adxl.data_count + 5 > (int)sizeof(o->u.adxl.data)) {
        ks_adxl_report(k, o);
    }
    if (fifo >= 31) {
        o->u.adxl.limit_count++;
    }
    return fifo;
}

static void ks_adxl_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    int fifo, n = 0;

    if (!o->u.adxl.on) {
        /* the first: the chip is told to measure */
        KsObj *spi = ks_adxl_spi(k, o);
        uint8_t out[2] = { ADXL_POWER_CTL, 0x08 }, in[2];

        if (spi) {
            ks_spi_do(k, spi, out, in, 2);
        }
        o->u.adxl.on = true;
        ks_timer_set(k, tm, tm->t + o->u.adxl.rest_ticks);
        return;
    }
    do {
        fifo = ks_adxl_take(k, o);
    } while (fifo > 1 && ++n < 32);
    ks_timer_set(k, tm, tm->t + o->u.adxl.rest_ticks);
}

static void ks_config_adxl345(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_ADXL);

    if (o) {
        o->tm.fn = ks_adxl_event;
        o->u.adxl.spi_oid = a[1];
    }
}

static void ks_adxl_status(KSim *k, KsObj *o)
{
    KsObj *spi = ks_adxl_spi(k, o);
    uint8_t out[2] = { ADXL_FIFO_STATUS | ADXL_READ }, in[2] = { 0, 0 };

    if (spi) {
        ks_spi_do(k, spi, out, in, 2);
    }
    /* the look at the chip took a transfer of two bytes: some tens of microseconds */
    if (!ks_have(k, KR_ADXL_STATUS)) {
        /* the newer form: what waits, in bytes - here and in the chip's queue */
        KS_SEND(k, KR_BULK_STATUS, o->oid, (uint32_t)k->now, (uint32_t)ks_us(k, 20), o->u.adxl.sequence,
                o->u.adxl.data_count + 5 * (in[1] & 0x7f), o->u.adxl.limit_count);
        return;
    }
    KS_SEND(k, KR_ADXL_STATUS, o->oid, (uint32_t)k->now, (uint32_t)ks_us(k, 20), o->u.adxl.sequence, o->u.adxl.data_count, in[1] & 0x7f, o->u.adxl.limit_count);
}

static void ks_query_adxl345(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ADXL);
    KsObj *spi;

    if (!o) {
        return;
    }
    spi = ks_adxl_spi(k, o);
    ks_timer_del(k, &o->tm);
    if (!a[2]) {
        /* the end: the chip is told to stop, what it still holds is taken and sent */
        uint8_t out[2] = { ADXL_POWER_CTL, 0x00 }, in[2];
        int n = 0;

        if (!o->u.adxl.on) {
            return;
        }
        if (spi) {
            ks_spi_do(k, spi, out, in, 2);
        }
        o->u.adxl.on = false;
        while (n++ < 33) {
            uint8_t q[2] = { ADXL_FIFO_STATUS | ADXL_READ }, r[2] = { 0, 0 };

            if (spi) {
                ks_spi_do(k, spi, q, r, 2);
            }
            if (!(r[1] & 0x7f)) {
                break;
            }
            ks_adxl_take(k, o);
        }
        if (o->u.adxl.data_count) {
            ks_adxl_report(k, o);
        }
        ks_adxl_status(k, o);
        return;
    }
    o->u.adxl.rest_ticks = a[2];
    o->u.adxl.sequence = o->u.adxl.limit_count = 0;
    o->u.adxl.data_count = 0;
    o->u.adxl.on = false;
    if (!ks_too_close(k, ks_clock64(k, a[1]))) {
        return;
    }
    ks_timer_set(k, &o->tm, ks_clock64(k, a[1]) < k->now ? k->now : ks_clock64(k, a[1]));
}

static void ks_query_adxl345_status(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ADXL);

    if (o) {
        ks_adxl_status(k, o);
    }
}

/* ---- buttons (a filament switch) ---- */

static void ks_buttons_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    uint8_t cur = 0;
    int i;

    for (i = 0; i < o->u.btn.n; i++) {
        cur |= (k->hw.pin_in(k->hw.opaque, o->u.btn.pin[i]) ? 1 : 0) << i;
    }
    /* taken when two looks in a row see the same */
    if (cur == o->u.btn.last && cur != o->u.btn.pressed) {
        o->u.btn.pressed = cur;
        if (o->u.btn.nreport < 8) {
            o->u.btn.report[o->u.btn.nreport++] = cur;
        }
        o->u.btn.retransmit = 0;
    }
    o->u.btn.last = cur;
    if (o->u.btn.nreport) {
        /* said at once, and again every retransmit_count looks until the printer's computer has said it has it */
        if (!o->u.btn.retransmit) {
            ks_send(k, KR_BUTTONS_STATE, (const int64_t[]){ o->oid, o->u.btn.ack_count, o->u.btn.nreport }, o->u.btn.report, o->u.btn.nreport);
            o->u.btn.retransmit = o->u.btn.retransmit_count;
        } else {
            o->u.btn.retransmit--;
        }
    }
    ks_timer_set(k, tm, tm->t + o->u.btn.rest_ticks);
}

static void ks_config_buttons(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_BUTTONS);

    if (!o) {
        return;
    }
    if (a[1] > 8) {
        ks_shutdown(k, "Max of 8 buttons");
        return;
    }
    o->tm.fn = ks_buttons_event;
    o->u.btn.n = a[1];
}

static void ks_buttons_add(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_BUTTONS);

    if (!o) {
        return;
    }
    if (a[1] < 0 || a[1] >= o->u.btn.n) {
        ks_shutdown(k, "Set button past maximum button count");
        return;
    }
    o->u.btn.pin[a[1]] = a[2];
    k->hw.pin_input(k->hw.opaque, a[2], !!a[3]);
}

static void ks_buttons_query(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_BUTTONS);
    uint64_t clock = ks_clock64(k, a[1]);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    if (!a[2]) {
        return;
    }
    o->u.btn.rest_ticks = a[2];
    o->u.btn.retransmit_count = a[3];
    o->u.btn.invert = a[4];
    /* what counts as "nothing pressed" to begin with: the first report says how it is */
    o->u.btn.pressed = o->u.btn.last = o->u.btn.invert & ((1 << o->u.btn.n) - 1);
    o->u.btn.nreport = 0;
    o->u.btn.ack_count = 0;
    ks_timer_set(k, &o->tm, clock < k->now ? k->now : clock);
}

static void ks_buttons_ack(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_BUTTONS);
    int n = a[1];

    if (!o) {
        return;
    }
    if (n > o->u.btn.nreport) {
        n = o->u.btn.nreport;
    }
    memmove(o->u.btn.report, o->u.btn.report + n, o->u.btn.nreport - n);
    o->u.btn.nreport -= n;
    o->u.btn.ack_count += n;
    o->u.btn.retransmit = 0;
}

/* ---- a counter of edges (a fan's speed signal, Klipper's own way) ---- */

static void ks_counter_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    uint8_t now = !!k->hw.pin_in(k->hw.opaque, o->u.cnt.pin);

    if (now != o->u.cnt.last) {
        o->u.cnt.last = now;
        o->u.cnt.count++;
        o->u.cnt.count_clock = tm->t;
    }
    if (tm->t >= o->u.cnt.next_report) {
        o->u.cnt.next_report += o->u.cnt.sample_ticks;
        KS_SEND(k, KR_COUNTER_STATE, o->oid, (uint32_t)o->u.cnt.next_report, o->u.cnt.count, (uint32_t)o->u.cnt.count_clock);
    }
    ks_timer_set(k, tm, tm->t + o->u.cnt.poll_ticks);
}

static void ks_config_counter(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_COUNTER);

    if (o) {
        o->tm.fn = ks_counter_event;
        o->u.cnt.pin = a[1];
        k->hw.pin_input(k->hw.opaque, a[1], !!a[2]);
    }
}

static void ks_query_counter(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_COUNTER);
    uint64_t clock = ks_clock64(k, a[1]);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    if (!a[2]) {
        return;
    }
    o->u.cnt.poll_ticks = a[2];
    o->u.cnt.sample_ticks = a[3];
    o->u.cnt.next_report = clock < k->now ? k->now : clock;
    ks_timer_set(k, &o->tm, o->u.cnt.next_report);
}

/* ---- light strips ---- */

static void ks_config_neopixel(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_NEOPIXEL);

    if (!o) {
        return;
    }
    if (a[2] <= 0 || a[2] > 4096) {
        ks_shutdown(k, "Invalid neopixel data_size");
        return;
    }
    o->u.neo.pin = a[1];
    o->u.neo.size = a[2];
    o->u.neo.data = calloc(1, o->u.neo.size);
    ks_pin_out(k, a[1], 0);
}

static void ks_neopixel_update(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_NEOPIXEL);

    if (!o) {
        return;
    }
    if (a[1] < 0 || a[1] + dlen > o->u.neo.size) {
        ks_shutdown(k, "Invalid neopixel update command");
        return;
    }
    memcpy(o->u.neo.data + a[1], data, dlen);
}

static void ks_neopixel_send(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_NEOPIXEL);

    if (o) {
        if (k->hw.leds) {
            k->hw.leds(k->hw.opaque, o->u.neo.pin, o->u.neo.data, o->u.neo.size);
        }
        KS_SEND(k, KR_NEOPIXEL_RESULT, a[0], 1);
    }
}

/* ---- what this family registers ---- */

static KsRsp *const ks_devices_rsps[] = {
    KR_TMCUART, KR_SPI_TRANSFER, KR_ADXL_DATA, KR_ADXL_STATUS, KR_BUTTONS_STATE, KR_COUNTER_STATE, KR_NEOPIXEL_RESULT, KR_BULK_DATA, KR_BULK_STATUS,
    NULL
};

static const KsCmd ks_devices_cmds[] = {
    { "config_tmcuart oid=%c rx_pin=%u pull_up=%c tx_pin=%u bit_time=%u", ks_config_tmcuart },
    { "tmcuart_send oid=%c write=%*s read=%c", ks_tmcuart_send },
    { "config_spi oid=%c pin=%u cs_active_high=%c", ks_config_spi },
    { "config_spi_without_cs oid=%c", ks_config_spi_without_cs },
    { "spi_set_bus oid=%c spi_bus=%u mode=%u rate=%u", ks_spi_set_bus },
    { "spi_set_software_bus oid=%c miso_pin=%u mosi_pin=%u sclk_pin=%u mode=%u rate=%u", ks_spi_set_bus },
    { "spi_transfer oid=%c data=%*s", ks_spi_transfer },
    { "spi_send oid=%c data=%*s", ks_spi_send },
    { "config_adxl345 oid=%c spi_oid=%c", ks_config_adxl345 },
    { "query_adxl345 oid=%c clock=%u rest_ticks=%u", ks_query_adxl345 },
    { "query_adxl345_status oid=%c", ks_query_adxl345_status },
    { "config_buttons oid=%c button_count=%c", ks_config_buttons },
    { "buttons_add oid=%c pos=%c pin=%u pull_up=%c", ks_buttons_add },
    { "buttons_query oid=%c clock=%u rest_ticks=%u retransmit_count=%c invert=%c", ks_buttons_query },
    { "buttons_ack oid=%c count=%c", ks_buttons_ack },
    { "config_counter oid=%c pin=%u pull_up=%c", ks_config_counter },
    { "query_counter oid=%c clock=%u poll_ticks=%u sample_ticks=%u", ks_query_counter },
    { "config_neopixel oid=%c pin=%u data_size=%hu bit_max_ticks=%u reset_min_ticks=%u", ks_config_neopixel },
    { "neopixel_update oid=%c pos=%hu data=%*s", ks_neopixel_update },
    { "neopixel_send oid=%c", ks_neopixel_send },
    { NULL }
};

KSIM_REGISTER(devices, ks_devices_cmds, ks_devices_rsps, NULL);
