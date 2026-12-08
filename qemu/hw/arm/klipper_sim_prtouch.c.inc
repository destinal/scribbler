/*
 * Creality's nozzle-pressure probe ("prtouch_v2") as its firmware side behaves, for a
 * simulated chip (klipper_sim.c.inc includes this).
 *
 * The probe is two halves on two chips joined by one wire, the "swap" line:
 *   - the gauges' half (the K1's bed chip): strain gauges' converters (HX711) read as they
 *     become ready, the last 32 readings kept with their times; while a probing runs each
 *     reading is tested for "the nozzle has touched", and when enough gauges say so the swap
 *     line is raised and the 32 readings are sent, two a message;
 *   - the motor's half (the mainboard's chip): Z stepped by the chip itself at a steady rate
 *     (after a short run-up), the time and the count of steps left kept whenever the steps left
 *     are a multiple of send_step_duty, in a ring of 32; when the swap line rises - or the steps
 *     run out, or the host asks it to stop - it keeps one more, puts the direction pins back as
 *     they were and sends the ring, oldest first. The ring starts each run as 32 entries of the
 *     start's time and 0 steps, so a short run's record begins with those and ends with its own
 *     (Klipper's side takes the last entry as where the motor stopped).
 * Klipper's side (Creality's compiled module) fits the two records together by the moment of
 * the trigger, which both chips saw on the wire.
 *
 * Times are the probe's own ticks: sys_time_duty microseconds each (100), kept to whole
 * milliseconds, counted from the chip's start.
 *
 * "Touched", a gauge at a time, on its readings less its resting value, smoothed
 * (new = k1 * reading + (1 - k1) * last, k1 in thousandths: tri_lftr_k1):
 *   the last three are above max_hold, half of it and a third of it; or
 *   the record is full, the last three rise, every earlier one is below all three, and the
 *   last is at least min_hold.
 * Both records are sent oldest first, all 32 entries from the one the next would overwrite; each
 * run starts its record as 32 entries of the start's time and 0, so a short run's record ends
 * with its own entries.  (The firmware's gauge record starts with 31 such entries counted when
 * tri_dir is not 0; not modelled.)
 * Learnt from the firmware's compiled object and from the lines of emulated chips; the
 * firmware's filter also cuts spikes (tri_hftr_cut), which is not modelled: the simulated
 * gauges have none.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/* the responses this family sends, as the firmware's dictionary has them */
KS_RESPONSE(KR_DEBUG_PRTOUCH, "debug_prtouch oid=%c version=%u arg[0]=%u arg[1]=%u arg[2]=%u arg[3]=%u arg[4]=%u arg[5]=%u");
KS_RESPONSE(KR_WRITE_SWAP, "resault_write_swap_prtouch oid=%c");
KS_RESPONSE(KR_READ_SWAP, "result_read_swap_prtouch oid=%c sta=%c");
KS_RESPONSE(KR_DEAL_AVGS, "result_deal_avgs_prtouch oid=%c ch0=%i ch1=%i ch2=%i ch3=%i");
KS_RESPONSE(KR_READ_PRES, "result_read_pres_prtouch oid=%c tick=%u ch0=%i ch1=%i ch2=%i ch3=%i");
KS_RESPONSE(KR_RUN_PRES, "result_run_pres_prtouch oid=%c index=%c tri_time=%u tri_chs=%c buf_cnt=%u tick_0=%u ch0_0=%i ch1_0=%i ch2_0=%i ch3_0=%i tick_1=%u ch0_1=%i ch1_1=%i ch2_1=%i ch3_1=%i");
KS_RESPONSE(KR_RUN_STEP, "result_run_step_prtouch oid=%c index=%c tri_time=%u tick0=%u tick1=%u tick2=%u tick3=%u step0=%u step1=%u step2=%u step3=%u");
KS_RESPONSE(KR_MANUAL_PRES, "resault_manual_get_pres oid=%c index=%c tri_time=%u tri_chs=%c buf_cnt=%u tick_0=%u ch0_0=%i ch1_0=%i ch2_0=%i ch3_0=%i tick_1=%u ch0_1=%i ch1_1=%i ch2_1=%i ch3_1=%i");
KS_RESPONSE(KR_MANUAL_STEPS, "result_manual_get_steps oid=%c index=%c tri_time=%u tick0=%u tick1=%u tick2=%u tick3=%u step0=%u step1=%u step2=%u step3=%u");

/* what the family keeps of its oids */
typedef struct KsPres {               /* the gauges' side of Creality's nozzle-pressure probe */
    int n, clk[4], sda[4], swap_pin;
    bool use_adc;                       /* inputs on the converter (clk: the input), klipper_sim_nebula.c.inc */
    int adc_every, adc_wait;            /* ... read every adc_every ms (acq_ms) */
    uint32_t tick_ticks;                /* the chip's clock ticks to one of the probe's (sys_time_duty us) */
    int32_t base[4];
    /* averaging (deal_avgs) */
    int avg_left, avg_n;
    int64_t avg_sum[4];
    /* streaming (read_pres) */
    uint32_t acq_ticks;
    int read_left;
    /* running (start_pres) */
    bool run, sending;
    uint8_t tri_dir, need_cnt, send_ms;
    uint32_t min_hold, max_hold, hftr_cut, lftr_k1;
    uint32_t ring_tick[32];
    int32_t ring[32][4];
    int ring_n, send_at, over_cnt;
    uint32_t buf_cnt, tri_time;
    uint8_t tri_chs;
} KsPres;

typedef struct KsZs {               /* the motor's side of it: Z stepped by the chip itself */
    int n, dir[4], step[4], swap_pin;
    uint8_t dir_inv[4], step_inv[4], level[4];
    uint8_t dir_was[4];                 /* the direction pins as they were before a run, put back after it */
    uint32_t tick_ticks;
    bool run, sending, stop_asked, auto_rtn;
    uint8_t dir_now, send_ms, duty, low_spd_nul;
    uint32_t step_cnt, done, step_us, acc_cnt, cur_us;
    uint32_t ring_tick[32], ring_step[32];
    int ring_n, send_at;
    uint32_t tri_time;
} KsZs;

static void ks_pres_stop(KSim *k, KsObj *o);
static void ks_zs_stop(KSim *k, KsObj *o);

KS_KIND(KO_PRES, ks_pres_stop, NULL, sizeof(KsPres));
KS_KIND(KO_ZSTEP, ks_zs_stop, NULL, sizeof(KsZs));
#define ks_pres(o)  ((KsPres *)(o)->x)
#define ks_zs(o)    ((KsZs *)(o)->x)

#define KS_PR_VERSION   307             /* what this firmware's probe code says of itself in its debug lines */
#define KS_PR_RING      32

/* the sensor on an analogue input (use_adc: the CR-10 SE's) */
#include "klipper_sim_nebula.c.inc"

static uint32_t ks_pr_tick(KSim *k, uint32_t tick_ticks)
{
    /* whole milliseconds, in ticks of sys_time_duty microseconds */
    uint64_t ms = (uint64_t)(k->now / (k->freq / 1000));
    uint64_t per_ms = (uint64_t)(k->freq / 1000) / (tick_ticks ? tick_ticks : 1);

    return (uint32_t)(ms * (per_ms ? per_ms : 1));
}

static void ks_pr_debug(KSim *k, int oid, int64_t a1, int64_t a2, int64_t a3, int64_t a4, int64_t a5)
{
    if (ks_have(k, KR_DEBUG_PRTOUCH)) {
        KS_SEND(k, KR_DEBUG_PRTOUCH, oid, KS_PR_VERSION, oid, a1, a2, a3, a4, a5);
    }
}

/* ---- the gauges' half ---- */

static bool ks_pres_take(KSim *k, KsObj *o, int32_t v[4])
{
    int i;

    if (ks_pres(o)->use_adc) {
        return ks_pres_adc_take(k, o, v);
    }
    if (!k->hw.gauge) {
        return false;
    }
    for (i = 0; i < ks_pres(o)->n; i++) {
        if (!k->hw.gauge(k->hw.opaque, ks_pres(o)->clk[i], ks_pres(o)->sda[i], NULL)) {
            return false;               /* all are read together, when the last is ready */
        }
    }
    memset(v, 0, 4 * sizeof(v[0]));
    for (i = 0; i < ks_pres(o)->n; i++) {
        k->hw.gauge(k->hw.opaque, ks_pres(o)->clk[i], ks_pres(o)->sda[i], &v[i]);
    }
    return true;
}

static void ks_pres_swap(KSim *k, KsObj *o, int level)
{
    k->hw.pin_out(k->hw.opaque, ks_pres(o)->swap_pin, level);
}

static void ks_pres_stop(KSim *k, KsObj *o)
{
    ks_pres(o)->run = ks_pres(o)->sending = false;
    ks_pres(o)->read_left = ks_pres(o)->avg_left = 0;
    ks_timer_del(k, &o->tm);
    ks_timer_del(k, &o->tm2);
}

/* how many gauges say "touched" (and which, in tri_chs) */
static int ks_pres_touched(KsObj *o)
{
    int ch, i, n = 0;
    double k1 = ks_pres(o)->lftr_k1 > 0 && ks_pres(o)->lftr_k1 <= 1000 ? ks_pres(o)->lftr_k1 / 1000.0 : 1;

    ks_pres(o)->tri_chs = 0;
    if (ks_pres(o)->ring_n < 3) {
        return 0;
    }
    for (ch = 0; ch < ks_pres(o)->n; ch++) {
        double f[KS_PR_RING] = { 0 }, sign = ks_pres(o)->tri_dir ? -1 : 1;
        int len = ks_pres(o)->ring_n < KS_PR_RING ? ks_pres(o)->ring_n : KS_PR_RING;
        bool hit;

        for (i = 0; i < len; i++) {
            double x = sign * ks_pres(o)->ring[(ks_pres(o)->ring_n - len + i) % KS_PR_RING][ch];

            f[i] = i ? k1 * x + (1 - k1) * f[i - 1] : x;
        }
        hit = f[len - 1] > ks_pres(o)->max_hold && f[len - 2] > ks_pres(o)->max_hold / 2 && f[len - 3] > ks_pres(o)->max_hold / 3;
        if (!hit && len == KS_PR_RING && f[len - 1] > f[len - 2] && f[len - 2] > f[len - 3] && f[len - 1] >= ks_pres(o)->min_hold) {
            hit = true;
            for (i = 0; i < len - 3; i++) {
                hit = hit && f[i] < f[len - 3];
            }
        }
        if (hit) {
            ks_pres(o)->tri_chs |= 1 << ch;
            n++;
        }
    }
    return n;
}

/*
 * Two entries of the record, oldest first: the whole ring of 32 from the entry the next reading
 * would overwrite - a record not yet full begins with what the start put there (its time, 0),
 * as the firmware sends it.
 */
static void ks_pres_send_pair(KSim *k, KsObj *o, const KsRsp *which, int index)
{
    int64_t v[15] = { o->oid, index, ks_pres(o)->tri_time, ks_pres(o)->tri_chs, ks_pres(o)->buf_cnt };
    int i, c;

    for (i = 0; i < 2 && index + i < KS_PR_RING; i++) {
        int at = (ks_pres(o)->ring_n + index + i) % KS_PR_RING;

        v[5 + 5 * i] = ks_pres(o)->ring_tick[at];
        for (c = 0; c < 4; c++) {
            v[6 + 5 * i + c] = ks_pres(o)->ring[at][c];
        }
    }
    ks_send(k, which, v, NULL, 0);
}

/* every millisecond while something is wanted of the gauges */
static void ks_pres_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    int32_t v[4];
    int i;

    if (!ks_pres(o)->run && !ks_pres(o)->read_left && !ks_pres(o)->avg_left) {
        return;
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, 1000));
    if (!ks_pres_take(k, o, v)) {
        return;
    }
    if (ks_pres(o)->avg_left) {
        for (i = 0; i < 4; i++) {
            ks_pres(o)->avg_sum[i] += v[i];
        }
        ks_pres(o)->avg_n++;
        if (!--ks_pres(o)->avg_left) {
            for (i = 0; i < 4; i++) {
                ks_pres(o)->base[i] = ks_pres(o)->avg_sum[i] / ks_pres(o)->avg_n;
            }
            KS_SEND(k, KR_DEAL_AVGS, o->oid, ks_pres(o)->base[0], ks_pres(o)->base[1], ks_pres(o)->base[2], ks_pres(o)->base[3]);
            ks_release(k);
        }
        return;
    }
    for (i = 0; i < 4 && !ks_pres(o)->use_adc; i++) {
        v[i] -= ks_pres(o)->base[i];         /* (an analogue input's readings are kept as they are) */
    }
    if (ks_pres(o)->read_left) {
        KS_SEND(k, KR_READ_PRES, o->oid, ks_pr_tick(k, ks_pres(o)->tick_ticks), v[0], v[1], v[2], v[3]);
        ks_pres(o)->read_left--;
        return;
    }
    /* a probing runs */
    memcpy(ks_pres(o)->ring[ks_pres(o)->ring_n % KS_PR_RING], v, sizeof(v));
    ks_pres(o)->ring_tick[ks_pres(o)->ring_n % KS_PR_RING] = ks_pr_tick(k, ks_pres(o)->tick_ticks);
    ks_pres(o)->ring_n++;
    ks_pres(o)->buf_cnt++;
    if ((ks_pres(o)->use_adc ? ks_pres_adc_touched(o) : ks_pres_touched(o)) >= (ks_pres(o)->need_cnt ? ks_pres(o)->need_cnt : 1)) {
        ks_pres(o)->run = false;
        ks_pres(o)->tri_time = ks_pr_tick(k, ks_pres(o)->tick_ticks);
        if (ks_pres(o)->use_adc) {
            ks_pres_adc_settle(o);         /* the record as it was tested (klipper_sim_nebula.c.inc) */
        }
        ks_pres_swap(k, o, 1);
        /* the record goes out two readings a message, send_ms apart */
        ks_pres(o)->sending = true;
        ks_pres(o)->send_at = 0;
        ks_timer_set(k, &o->tm2, k->now + ks_us(k, 1000.0 * (ks_pres(o)->send_ms ? ks_pres(o)->send_ms : 1)));
    }
}

static void ks_pres_send_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;

    if (!ks_pres(o)->sending) {
        return;
    }
    ks_pres_send_pair(k, o, KR_RUN_PRES, ks_pres(o)->send_at);
    ks_pres(o)->send_at += 2;
    if (ks_pres(o)->send_at >= KS_PR_RING) {
        ks_pres(o)->sending = false;
        return;
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, 1000.0 * (ks_pres(o)->send_ms ? ks_pres(o)->send_ms : 1)));
}

static void ks_config_pres_prtouch(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_PRES);

    if (!o) {
        return;
    }
    /* gauges on analogue inputs (the CR-10 SE's): another reading and another test (klipper_sim_nebula.c.inc) */
    ks_pres(o)->use_adc = !!a[1];
    ks_pres(o)->adc_every = 1;
    if (a[2] < 1 || a[2] > 4) {
        ks_shutdown(k, "Max of 4 hx711");
        return;
    }
    o->tm.fn = ks_pres_event;
    o->tm2.fn = ks_pres_send_event;
    ks_pres(o)->n = a[2];
    ks_pres(o)->swap_pin = a[3];
    ks_pres(o)->tick_ticks = ks_us(k, a[4] ? a[4] : 100);
    ks_pres_swap(k, o, 0);
    ks_pr_debug(k, o->oid, a[1], a[2], a[3], a[4], 40);
}

static void ks_add_pres_prtouch(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_PRES);

    if (!o) {
        return;
    }
    if (a[1] < 0 || a[1] >= ks_pres(o)->n) {
        ks_shutdown(k, "Set hx711 past maximum count");
        return;
    }
    ks_pres(o)->clk[a[1]] = a[2];
    ks_pres(o)->sda[a[1]] = a[3];
    if (!ks_pres(o)->use_adc) {
        k->hw.pin_out(k->hw.opaque, a[2], 0);
        k->hw.pin_input(k->hw.opaque, a[3], 0);
    }
    ks_pr_debug(k, o->oid, a[1], a[2], a[3], 0, 0);
}

static void ks_write_swap_prtouch(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_PRES);

    if (o) {
        ks_pres_swap(k, o, !!a[1]);
        ks_pr_debug(k, o->oid, a[1], 0, 0, 0, 0);
        KS_SEND(k, KR_WRITE_SWAP, o->oid);
    }
}

static void ks_pres_arm(KSim *k, KsObj *o)
{
    if (!o->tm.at) {
        ks_timer_set(k, &o->tm, k->now + ks_us(k, 1000));
    }
}

/* the resting values: the mean of base_cnt readings, which every later reading is taken against */
static void ks_deal_avgs_prtouch(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_PRES);

    if (!o) {
        return;
    }
    ks_pr_debug(k, o->oid, a[1], 0, 0, 0, 0);
    /* the firmware reads its gauges there and then and comes back with the answer: the line waits */
    ks_hold(k);
    memset(ks_pres(o)->avg_sum, 0, sizeof(ks_pres(o)->avg_sum));
    ks_pres(o)->avg_n = 0;
    ks_pres(o)->avg_left = a[1] > 0 ? a[1] : 1;
    ks_pres_arm(k, o);
}

/* cnt readings sent as they come (0: no more) */
static void ks_read_pres_prtouch(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_PRES);

    if (!o) {
        return;
    }
    ks_pres(o)->read_left = a[2];
    if (ks_pres(o)->use_adc) {
        ks_pres(o)->adc_every = a[1] > 0 ? a[1] : 1;
        ks_pres(o)->adc_wait = 0;
    }
    if (a[2]) {
        ks_pr_debug(k, o->oid, a[1], a[2], 0, 0, 0);
        ks_pres_arm(k, o);
    }
}

static void ks_start_pres_prtouch(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_PRES);
    int i;

    if (!o) {
        return;
    }
    ks_pr_debug(k, o->oid, a[1], a[2], a[3], a[4], a[5]);
    ks_pres(o)->sending = false;
    ks_timer_del(k, &o->tm2);
    if (!a[2]) {
        /* acq_ms 0: the probing is over */
        ks_pres(o)->run = false;
        ks_pres_swap(k, o, 0);
        return;
    }
    ks_pres(o)->tri_dir = a[1];
    if (ks_pres(o)->use_adc) {
        ks_pres(o)->adc_every = a[2];
        ks_pres(o)->adc_wait = 0;
    }
    ks_pres(o)->send_ms = a[3];
    ks_pres(o)->need_cnt = a[4];
    ks_pres(o)->hftr_cut = a[5];
    ks_pres(o)->lftr_k1 = a[6];
    ks_pres(o)->min_hold = a[7];
    ks_pres(o)->max_hold = a[8];
    /* the record as the firmware starts it: every time the start's, every reading 0 */
    ks_pres(o)->ring_n = 0;
    memset(ks_pres(o)->ring, 0, sizeof(ks_pres(o)->ring));
    for (i = 0; i < KS_PR_RING; i++) {
        ks_pres(o)->ring_tick[i] = ks_pr_tick(k, ks_pres(o)->tick_ticks);
    }
    ks_pres(o)->buf_cnt = 0;
    ks_pres(o)->tri_time = 0;
    ks_pres(o)->tri_chs = 0;
    ks_pres(o)->run = true;
    ks_pres_swap(k, o, 0);
    ks_pres_arm(k, o);
}

static void ks_manual_get_pres(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_PRES);

    if (o && a[1] >= 0 && a[1] < KS_PR_RING) {
        ks_pres_send_pair(k, o, KR_MANUAL_PRES, a[1]);
    }
}

/* ---- the motor's half ---- */

static void ks_zs_stop(KSim *k, KsObj *o)
{
    ks_zs(o)->run = ks_zs(o)->sending = false;
    ks_timer_del(k, &o->tm);
    ks_timer_del(k, &o->tm2);
}

static void ks_zs_note(KSim *k, KsObj *o)
{
    ks_zs(o)->ring_tick[ks_zs(o)->ring_n % KS_PR_RING] = ks_pr_tick(k, ks_zs(o)->tick_ticks);
    ks_zs(o)->ring_step[ks_zs(o)->ring_n % KS_PR_RING] = ks_zs(o)->step_cnt - ks_zs(o)->done;
    ks_zs(o)->ring_n++;
}

/*
 * The ring put in order for sending, as the firmware does before its first message: 32 entries
 * from the oldest (the one the next note would overwrite), so a ring not yet full begins with
 * the entries the start filled in and ends with the last note. manual_get_steps reads the ring
 * as it stands: in order once this ran.
 */
static void ks_zs_in_order(KsObj *o)
{
    uint32_t tick[KS_PR_RING], step[KS_PR_RING];
    int i;

    if (!ks_zs(o)->ring_n) {
        return;
    }
    for (i = 0; i < KS_PR_RING; i++) {
        tick[i] = ks_zs(o)->ring_tick[(ks_zs(o)->ring_n + i) % KS_PR_RING];
        step[i] = ks_zs(o)->ring_step[(ks_zs(o)->ring_n + i) % KS_PR_RING];
    }
    memcpy(ks_zs(o)->ring_tick, tick, sizeof(tick));
    memcpy(ks_zs(o)->ring_step, step, sizeof(step));
    ks_zs(o)->ring_n = 0;
}

static void ks_zs_send_four(KSim *k, KsObj *o, const KsRsp *which, int index)
{
    int64_t v[11] = { o->oid, index, ks_zs(o)->tri_time };
    int i;

    for (i = 0; i < 4 && index + i < KS_PR_RING; i++) {
        v[3 + i] = ks_zs(o)->ring_tick[index + i];
        v[7 + i] = ks_zs(o)->ring_step[index + i];
    }
    ks_send(k, which, v, NULL, 0);
}

/* the direction pins set for a run, as they were kept to be put back after it */
static void ks_zs_dirs(KSim *k, KsObj *o, bool dir)
{
    int i;

    for (i = 0; i < ks_zs(o)->n; i++) {
        ks_zs(o)->dir_was[i] = k->pin_level[ks_zs(o)->dir[i] & 0xff];
        ks_pin_out(k, ks_zs(o)->dir[i], dir ^ ks_zs(o)->dir_inv[i]);
    }
}

static void ks_zs_dirs_back(KSim *k, KsObj *o)
{
    int i;

    for (i = 0; i < ks_zs(o)->n; i++) {
        ks_pin_out(k, ks_zs(o)->dir[i], ks_zs(o)->dir_was[i]);
    }
}

/* the motor stops: one more note; with auto_rtn it goes back the whole run's steps first */
static void ks_zs_finish(KSim *k, KsObj *o)
{
    ks_zs_note(k, o);
    ks_zs_dirs_back(k, o);
    if (ks_zs(o)->auto_rtn) {
        ks_zs(o)->auto_rtn = false;
        ks_zs(o)->done = 0;
        ks_zs_dirs(k, o, !ks_zs(o)->dir_now);
        return;
    }
    ks_zs(o)->run = false;
    ks_zs(o)->stop_asked = false;
    ks_timer_del(k, &o->tm);
    ks_zs(o)->sending = true;
    ks_zs(o)->send_at = 0;
    ks_timer_set(k, &o->tm2, k->now + ks_us(k, 1000.0 * (ks_zs(o)->send_ms ? ks_zs(o)->send_ms : 1)));
}

/*
 * A step, then the swap line - raised by the gauges' chip, the motor stops there. The firmware's
 * timer makes an edge at a time and looks after the second; here a whole pulse is one event.
 * tri_time is when the line was first seen up (0 if it never was).
 */
static void ks_zs_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    bool swap;
    int i;

    if (!ks_zs(o)->run) {
        return;
    }
    /* a whole pulse a step: two edges, which the drivers here count as two microsteps (Klipper's own steps are an edge each) */
    for (i = 0; i < ks_zs(o)->n; i++) {
        ks_pin_out(k, ks_zs(o)->step[i], !k->pin_level[ks_zs(o)->step[i] & 0xff]);
        ks_pin_out(k, ks_zs(o)->step[i], !k->pin_level[ks_zs(o)->step[i] & 0xff]);
    }
    ks_zs(o)->done++;
    k->steps++;
    swap = k->hw.pin_in(k->hw.opaque, ks_zs(o)->swap_pin);
    if (swap && !ks_zs(o)->tri_time) {
        ks_zs(o)->tri_time = ks_pr_tick(k, ks_zs(o)->tick_ticks);
    }
    if (ks_zs(o)->done >= ks_zs(o)->step_cnt || ks_zs(o)->stop_asked || swap) {
        ks_zs_finish(k, o);
        if (!ks_zs(o)->run) {
            return;
        }
    } else if (ks_zs(o)->duty && (ks_zs(o)->step_cnt - ks_zs(o)->done) % ks_zs(o)->duty == 0) {
        ks_zs_note(k, o);
    }
    /* the run-up: from low_spd_nul times the step's time down to it, over acc_ctl_cnt steps */
    if (ks_zs(o)->done < ks_zs(o)->acc_cnt && ks_zs(o)->low_spd_nul > 1) {
        ks_zs(o)->cur_us = ks_zs(o)->step_us + (uint64_t)ks_zs(o)->step_us * (ks_zs(o)->low_spd_nul - 1) * (ks_zs(o)->acc_cnt - ks_zs(o)->done) / ks_zs(o)->acc_cnt;
    } else {
        ks_zs(o)->cur_us = ks_zs(o)->step_us;
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, ks_zs(o)->cur_us));
}

static void ks_zs_send_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;

    if (!ks_zs(o)->sending) {
        return;
    }
    ks_zs_in_order(o);
    ks_zs_send_four(k, o, KR_RUN_STEP, ks_zs(o)->send_at);
    ks_zs(o)->send_at += 4;
    if (ks_zs(o)->send_at >= KS_PR_RING) {
        ks_zs(o)->sending = false;
        return;
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, 1000.0 * (ks_zs(o)->send_ms ? ks_zs(o)->send_ms : 1)));
}

static void ks_config_step_prtouch(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_ZSTEP);

    if (!o) {
        return;
    }
    if (a[1] < 1 || a[1] > 4) {
        ks_shutdown(k, "Max of 4 Z AXIS");
        return;
    }
    o->tm.fn = ks_zs_event;
    o->tm2.fn = ks_zs_send_event;
    ks_zs(o)->n = a[1];
    ks_zs(o)->swap_pin = a[2];
    ks_zs(o)->tick_ticks = ks_us(k, a[3] ? a[3] : 100);
    k->hw.pin_input(k->hw.opaque, a[2], 0);
    ks_pr_debug(k, o->oid, a[1], a[2], a[3], 0, 0);
}

static void ks_add_step_prtouch(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ZSTEP);

    if (!o) {
        return;
    }
    if (a[1] < 0 || a[1] >= ks_zs(o)->n) {
        ks_shutdown(k, "Set direct z ctl maximum count");
        return;
    }
    ks_zs(o)->dir[a[1]] = a[2];
    ks_zs(o)->step[a[1]] = a[3];
    ks_zs(o)->dir_inv[a[1]] = !!a[4];
    ks_zs(o)->step_inv[a[1]] = !!a[5];
    ks_pr_debug(k, o->oid, a[1], a[2], a[3], a[4], a[5]);
}

static void ks_read_swap_prtouch(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ZSTEP);

    if (o) {
        KS_SEND(k, KR_READ_SWAP, o->oid, !!k->hw.pin_in(k->hw.opaque, ks_zs(o)->swap_pin));
        ks_pr_debug(k, o->oid, 0, 0, 0, 0, 0);
    }
}

static void ks_start_step_prtouch(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ZSTEP);
    uint32_t now;
    int i;

    if (!o) {
        return;
    }
    ks_pr_debug(k, o->oid, a[1], a[2], a[3], a[4], a[5]);
    if (!a[2]) {
        /* send_ms 0: "stop" - a run stops at its next step and sends its record; one being sent goes on */
        ks_zs(o)->stop_asked = true;
        return;
    }
    ks_zs_stop(k, o);
    if (!a[3] || !a[4]) {
        return;                         /* no steps (the firmware would step on and on: not modelled) */
    }
    ks_zs(o)->dir_now = !!a[1];
    ks_zs(o)->send_ms = a[2];
    ks_zs(o)->step_cnt = a[3];
    ks_zs(o)->step_us = a[4];
    ks_zs(o)->acc_cnt = a[5];
    ks_zs(o)->low_spd_nul = a[6];
    ks_zs(o)->duty = a[7];
    ks_zs(o)->auto_rtn = a[8] == 1;
    ks_zs(o)->stop_asked = false;
    ks_zs(o)->done = 0;
    /* the ring as the firmware starts it: every time the start's, every count 0 */
    now = ks_pr_tick(k, ks_zs(o)->tick_ticks);
    ks_zs(o)->ring_n = 0;
    for (i = 0; i < KS_PR_RING; i++) {
        ks_zs(o)->ring_tick[i] = now;
        ks_zs(o)->ring_step[i] = 0;
    }
    ks_zs(o)->tri_time = 0;
    ks_zs(o)->run = true;
    ks_zs_dirs(k, o, ks_zs(o)->dir_now);
    ks_timer_set(k, &o->tm, k->now + ks_us(k, (double)ks_zs(o)->step_us * (ks_zs(o)->low_spd_nul ? ks_zs(o)->low_spd_nul : 1)));
}

static void ks_manual_get_steps(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ZSTEP);

    if (o && a[1] >= 0 && a[1] < KS_PR_RING) {
        ks_zs_send_four(k, o, KR_MANUAL_STEPS, a[1]);
    }
}

/* ---- what this family registers ---- */

static KsRsp *const ks_prtouch_rsps[] = {
    KR_DEBUG_PRTOUCH, KR_WRITE_SWAP, KR_READ_SWAP, KR_DEAL_AVGS, KR_READ_PRES, KR_RUN_PRES, KR_RUN_STEP,
    KR_MANUAL_PRES, KR_MANUAL_STEPS,
    NULL
};

static const KsCmd ks_prtouch_cmds[] = {
    { "config_pres_prtouch oid=%c use_adc=%c pres_cnt=%c swap_pin=%u sys_time_duty=%u", ks_config_pres_prtouch },
    { "add_pres_prtouch oid=%c index=%c clk_pin=%u sda_pin=%u", ks_add_pres_prtouch },
    { "write_swap_prtouch oid=%c sta=%c", ks_write_swap_prtouch },
    { "deal_avgs_prtouch oid=%c base_cnt=%c", ks_deal_avgs_prtouch },
    { "read_pres_prtouch oid=%c acq_ms=%u cnt=%u", ks_read_pres_prtouch },
    { "start_pres_prtouch oid=%c tri_dir=%c acq_ms=%c send_ms=%c need_cnt=%c tri_hftr_cut=%u tri_lftr_k1=%u min_hold=%u max_hold=%u", ks_start_pres_prtouch },
    { "manual_get_pres oid=%c index=%c", ks_manual_get_pres },
    { "config_step_prtouch oid=%c step_cnt=%c swap_pin=%u sys_time_duty=%u", ks_config_step_prtouch },
    { "add_step_prtouch oid=%c index=%c dir_pin=%u step_pin=%u dir_invert=%c step_invert=%c", ks_add_step_prtouch },
    { "read_swap_prtouch oid=%c", ks_read_swap_prtouch },
    { "start_step_prtouch oid=%c dir=%c send_ms=%c step_cnt=%u step_us=%u acc_ctl_cnt=%u low_spd_nul=%c send_step_duty=%c auto_rtn=%c", ks_start_step_prtouch },
    { "manual_get_steps oid=%c index=%c", ks_manual_get_steps },
    { NULL }
};

KSIM_REGISTER(prtouch, ks_prtouch_cmds, ks_prtouch_rsps, NULL);

/* the CFS-C line's probe (prtouch_v3) and the tunes its chips play on the motors */
#include "klipper_sim_prtouch3.c.inc"
