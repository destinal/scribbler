/*
 * An LIS2DW12 read as Klipper's first firmware for it reads it ("lis2dw_data" / "lis2dw_status",
 * before the bulk-sensor form the Creator 5's family has in klipper_sim_c5.c.inc).  Creality's
 * Hi and K2 family carry it: the Hi's tool head and bed chips, the K2s' tool head.  For the
 * simulated chip (klipper_sim.c.inc).  And, further down, the same chip as Klipper's later
 * firmware reads it (the Snapmaker U1's tool heads): "the later form".
 *
 * The firmware's source is published: src/sensor_lis2dw.c in Creality's releases
 * (github.com/CrealityOfficial/Hi_Klipper and K2_Series_Klipper, the same file in both; it is
 * Klipper's own file of 2023 by its heading).  The Hi's compiled tool-head firmware was
 * compared with it earlier (hi-lis2dw.md).  Written from what that code does, none of it
 * copied.
 *
 *   config_lis2dw oid spi_oid       the chip on that SPI oid.  (The Snapmaker U1's heads have this
 *       command too, with the later form of the queries: below.)
 *   query_lis2dw oid clock rest_ticks
 *       rest_ticks not 0: at `clock` the chip's queue is switched on (0x2E = 0xC0) and the
 *         counts begin at 0; from then on the firmware takes a measurement (seven bytes from
 *         0x28) and asks how many wait (0x2F): bits 5 to 0 the number, bit 6 "some were lost",
 *         which adds one to limit_count.  While the number IS 0 it takes the next at once -
 *         from the empty queue, the last measurement again - and once some wait it rests
 *         rest_ticks.  (The code's comment says the opposite, "more data in fifo - wake this
 *         task again"; its test is of a variable named fifo_empty that holds the number.  The
 *         emulated chip's recording shows what the code does: Klipper asks for 1600 a second
 *         and four in a rest, the queue of 32 is full from the first look on, and the firmware
 *         takes one measurement in every rest plus the transfers' time - 392 a second, the
 *         queue's oldest each time, the other three in four lost.)  Eight measurements of six
 *         bytes are one lis2dw_data.
 *       rest_ticks 0, the end: one more measurement is taken, the queue
 *         is switched off (0x2E = 0), the number waiting is asked; what is held is sent, and a
 *         lis2dw_status whose clock is the moment the queue was switched off.
 *   query_lis2dw_status oid         lis2dw_status: the clock, how long asking took, the next
 *       lis2dw_data's number, the bytes held here, the number waiting in the chip (five bits
 *       of it: 32 reads as 0), limit_count.
 *
 * The chip itself is the board's (KsHw.spi): its bytes are exchanged whole, and the time a
 * transfer takes on the firmware's software SPI is reckoned here (KS_LISQ_BYTE_US a byte: the
 * emulated Hi's tool head says 1257 or 1258 ticks of its 120 MHz for the two bytes of a
 * status).  A select pin with no chip on it: the line reads high, which the firmware takes
 * for 63 waiting and a loss at every look.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_LIS2DW_DATA, "lis2dw_data oid=%c sequence=%hu data=%*s");
KS_RESPONSE(KR_LIS2DW_STATUS, "lis2dw_status oid=%c clock=%u query_ticks=%u next_sequence=%hu buffered=%c fifo=%c limit_count=%hu");

#define KS_LISQ_DATAX0      0x28
#define KS_LISQ_FIFO_CTRL   0x2e
#define KS_LISQ_FIFO_SAMPLES 0x2f
#define KS_LISQ_READ        0x80
#define KS_LISQ_BYTE_US     5.24

typedef struct KsLisq {
    int spi_oid;
    uint32_t rest_ticks;
    uint16_t sequence, limit_count;
    bool begun;                         /* the queue was switched on: measurements are being taken */
    uint8_t data_count;
    uint8_t data[48];
} KsLisq;

static void ks_lisq_stop(KSim *k, KsObj *o);
KS_KIND(KO_LIS2DW_FIRST, ks_lisq_stop, NULL, sizeof(KsLisq));
#define ks_lisq(o)      ((KsLisq *)(o)->x)

/* a shutdown: the firmware's timer is gone, so nothing more is taken (the chip keeps measuring into its queue) */
static void ks_lisq_stop(KSim *k, KsObj *o)
{
    ks_lisq(o)->begun = false;
}

static void ks_lisq_transfer(KSim *k, KsObj *o, const uint8_t *out, uint8_t *in, int len)
{
    int s = ks_lisq(o)->spi_oid;
    KsObj *spi = s >= 0 && s < k->noid && k->oid[s] && k->oid[s]->kind == KO_SPI ? k->oid[s] : NULL;

    if (!spi || !ks_spi_do(k, spi, out, in, len)) {
        memset(in, 0xff, len);
    }
}

static void ks_lisq_report(KSim *k, KsObj *o)
{
    KsLisq *l = ks_lisq(o);

    ks_send(k, KR_LIS2DW_DATA, (const int64_t[]){ o->oid, l->sequence, l->data_count }, l->data, l->data_count);
    l->data_count = 0;
    l->sequence++;
}

/* one measurement taken from the chip; how many it says still wait */
static int ks_lisq_take(KSim *k, KsObj *o)
{
    KsLisq *l = ks_lisq(o);
    uint8_t out[7] = { KS_LISQ_DATAX0 | KS_LISQ_READ }, in[7], q[2] = { KS_LISQ_FIFO_SAMPLES | KS_LISQ_READ }, r[2];

    ks_lisq_transfer(k, o, out, in, 7);
    ks_lisq_transfer(k, o, q, r, 2);
    memcpy(l->data + l->data_count, in + 1, 6);
    l->data_count += 6;
    if (l->data_count + 6 > (int)sizeof(l->data)) {
        ks_lisq_report(k, o);
    }
    if (r[1] & 0x40) {
        l->limit_count++;
    }
    return r[1] & 0x3f;
}

static void ks_lisq_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsLisq *l = ks_lisq(o);

    if (!l->begun) {
        /* the first: the chip's queue is switched on */
        uint8_t out[2] = { KS_LISQ_FIFO_CTRL, 0xc0 }, in[2];

        ks_lisq_transfer(k, o, out, in, 2);
        l->begun = true;
        ks_timer_set(k, tm, k->now + ks_us(k, 2 * KS_LISQ_BYTE_US) + l->rest_ticks);
        return;
    }
    /* none waiting: the next at once, after the nine bytes this one took; else a rest (the firmware's test, as it is) */
    ks_timer_set(k, tm, k->now + ks_us(k, 9 * KS_LISQ_BYTE_US) + (ks_lisq_take(k, o) ? l->rest_ticks : 0));
}

static void ks_lisq_status(KSim *k, KsObj *o, uint64_t clock, uint32_t ticks, int fifo)
{
    KsLisq *l = ks_lisq(o);

    KS_SEND(k, KR_LIS2DW_STATUS, o->oid, (uint32_t)clock, ticks, l->sequence, l->data_count, fifo & 0x1f, l->limit_count);
}

/*
 * (The firmware looks the SPI oid up here and stops if it is none; Klipper configures the SPI oid first.  Here it is
 * looked up at each transfer, and one that is none answers nothing: the Snapmaker U1's heads have this command with
 * a later firmware's queries, and are configured as they were before this model.)
 */
static void ks_config_lis2dw_first(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_LIS2DW_FIRST);

    if (o) {
        o->tm.fn = ks_lisq_event;
        ks_lisq(o)->spi_oid = a[1];
    }
}

static void ks_query_lis2dw_first(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LIS2DW_FIRST);
    KsLisq *l;

    if (!o) {
        return;
    }
    l = ks_lisq(o);
    ks_timer_del(k, &o->tm);
    if (!a[2]) {
        /* the end: one more taken, the queue off, the number left asked; what is held goes out */
        uint8_t out[2] = { KS_LISQ_FIFO_CTRL, 0x00 }, in[2], q[2] = { KS_LISQ_FIFO_SAMPLES | KS_LISQ_READ }, r[2];

        l->begun = false;
        ks_lisq_take(k, o);
        ks_lisq_transfer(k, o, out, in, 2);
        ks_lisq_transfer(k, o, q, r, 2);
        if (l->data_count) {
            ks_lisq_report(k, o);
        }
        /* (its clock: after the nine bytes of the measurement taken) */
        ks_lisq_status(k, o, k->now + ks_us(k, 9 * KS_LISQ_BYTE_US), (uint32_t)ks_us(k, 2 * KS_LISQ_BYTE_US), r[1]);
        return;
    }
    l->rest_ticks = a[2];
    l->sequence = l->limit_count = 0;
    l->data_count = 0;
    l->begun = false;
    o->tm.fn = ks_lisq_event;
    /* (the firmware sets its timer to the clock as it is: one in the past is "Timer too close", as with every timer) */
    if (!ks_too_close(k, ks_clock64(k, a[1]))) {
        return;
    }
    ks_timer_set(k, &o->tm, ks_clock64(k, a[1]));
}

/*
 * ---- the later form: Klipper's bulk-sensor firmware for the chip, as the Snapmaker U1's tool heads have it ----
 *
 * Written from src/sensor_lis2dw.c and src/sensor_bulk.c of Snapmaker's published firmware source
 * (github.com/Snapmaker/u1-klipper; Klipper's own files of 2023 by their headings); none of it
 * copied.  The chip is configured by the command above; the printer itself switches the chip's
 * queue on and off (spi_send), the firmware only reads:
 *
 *   query_lis2dw oid rest_ticks     0: no more is taken.  Else the counts begin at 0 and, rest_ticks
 *       from now, the firmware takes a measurement (seven bytes from 0x28) and asks how many wait
 *       (0x2F: bits 5 to 0 the number, bit 6 "some were lost", which adds one to
 *       possible_overflows).  While some wait it takes the next at once - its task runs again -
 *       and when none waits it rests rest_ticks.  Eight measurements of six bytes are one
 *       sensor_bulk_data (the firmware's buffer of 52 bytes has no room for a ninth).
 *   query_lis2dw_status oid         sensor_bulk_status: the clock, how long asking the chip took,
 *       the next sensor_bulk_data's number, the bytes held here plus those waiting in the chip (six
 *       for each, of five bits of the number), possible_overflows.
 *
 * The time a transfer takes is reckoned as KS_LISB_BYTE_US a byte (the heads' hardware SPI at
 * 5 MHz: 1.6 us of clock a byte, and what the firmware does around it), and a task's turn
 * after the one before as KS_LISB_TURN_US.  (An emulated head's bus takes no time at all: its
 * query_ticks is 80 or 81, half a microsecond of the firmware's own instructions, where this
 * model says 576.  The host only uses it as the uncertainty of the status's clock.)
 * (query_sc7a20, the head's other possible sensor, has no
 * model: a head asked for it stops with the error that names the command.)
 */
#define KS_LISB_BYTE_US     2.0
#define KS_LISB_TURN_US     10.0
#define KS_LISB_ROOM        52          /* the firmware's buffer for one sensor_bulk_data */

static void ks_lisb_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsLisq *l = ks_lisq(o);
    uint8_t out[7] = { KS_LISQ_DATAX0 | KS_LISQ_READ }, in[7], q[2] = { KS_LISQ_FIFO_SAMPLES | KS_LISQ_READ }, r[2];

    ks_lisq_transfer(k, o, out, in, 7);
    ks_lisq_transfer(k, o, q, r, 2);
    memcpy(l->data + l->data_count, in + 1, 6);
    l->data_count += 6;
    if (l->data_count + 6 > KS_LISB_ROOM) {
        ks_send(k, KR_BULK_DATA, (const int64_t[]){ o->oid, l->sequence, l->data_count }, l->data, l->data_count);
        l->data_count = 0;
        l->sequence++;
    }
    if (r[1] & 0x40) {
        l->limit_count++;
    }
    /* some wait: the task's next turn; none: a rest, from the end of these nine bytes */
    ks_timer_set(k, tm, k->now + ks_us(k, 9 * KS_LISB_BYTE_US) + (r[1] & 0x3f ? ks_us(k, KS_LISB_TURN_US) : l->rest_ticks));
}

/* (klipper_sim_c5.c.inc has the command in this form for the Creator 5's chips: it hands an oid of this kind on to here) */
static void ks_query_lis2dw_bulk(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LIS2DW_FIRST);
    KsLisq *l;

    if (!o) {
        return;
    }
    l = ks_lisq(o);
    ks_timer_del(k, &o->tm);
    l->begun = false;
    if (!a[1]) {
        return;
    }
    l->rest_ticks = a[1];
    l->sequence = l->limit_count = 0;
    l->data_count = 0;
    o->tm.fn = ks_lisb_event;
    ks_timer_set(k, &o->tm, k->now + l->rest_ticks);
}

static void ks_lisb_status(KSim *k, KsObj *o)
{
    KsLisq *l = ks_lisq(o);
    uint8_t q[2] = { KS_LISQ_FIFO_SAMPLES | KS_LISQ_READ }, r[2];

    ks_lisq_transfer(k, o, q, r, 2);
    KS_SEND(k, KR_BULK_STATUS, o->oid, (uint32_t)k->now, (uint32_t)ks_us(k, 2 * KS_LISB_BYTE_US), l->sequence, l->data_count + (r[1] & 0x1f) * 6,
            l->limit_count);
}

/*
 * (klipper_sim_c5.c.inc's query_lis2dw_status has the same form: it hands an oid of this kind on to here.  Which
 * firmware this is, the first or the later, its dictionary says: the first has "lis2dw_status" to answer with.)
 */
static void ks_query_lis2dw_status_first(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LIS2DW_FIRST);
    uint8_t q[2] = { KS_LISQ_FIFO_SAMPLES | KS_LISQ_READ }, r[2];

    if (o && !ks_have(k, KR_LIS2DW_STATUS)) {
        ks_lisb_status(k, o);
        return;
    }
    if (o) {
        ks_lisq_transfer(k, o, q, r, 2);
        ks_lisq_status(k, o, k->now, (uint32_t)ks_us(k, 2 * KS_LISQ_BYTE_US), r[1]);
    }
}

static KsRsp *const ks_lis2dw_rsps[] = { KR_LIS2DW_DATA, KR_LIS2DW_STATUS, NULL };

static const KsCmd ks_lis2dw_cmds[] = {
    { "config_lis2dw oid=%c spi_oid=%c", ks_config_lis2dw_first },
    { "query_lis2dw oid=%c clock=%u rest_ticks=%u", ks_query_lis2dw_first },
    { "query_lis2dw_status oid=%c", ks_query_lis2dw_status_first },
    { "query_lis2dw oid=%c rest_ticks=%u", ks_query_lis2dw_bulk },     /* (the Creator 5's family, listed before this one, has it and hands on) */
    { NULL }
};

KSIM_REGISTER(lis2dw, ks_lis2dw_cmds, ks_lis2dw_rsps, NULL);
