/*
 * Creality's pressure probe of the K1 family's CFS-C line ("prtouch_v3"), its firmware side, for
 * a simulated chip (klipper_sim_prtouch.c.inc includes this).
 *
 * Unlike prtouch_v2 the chips do not step Z themselves: Klipper homes Z with an ordinary end
 * switch on the mainboard's "swap" pin, and the two halves only decide and record:
 *   - the gauges' half (the bed chip): up to four strain gauges' converters (HX711s on this line),
 *     each read as its conversion is ready while a probing runs; every reading goes through the
 *     firmware's filters, and when one gauge's filtered readings rise as the rule below wants,
 *     sampling stops and the swap pin is pulled low.  The last 64 readings of each gauge, raw
 *     and filtered, with their clocks, are kept for Klipper to read afterwards;
 *   - the motor's half (the mainboard chip): every aqc_tick clocks the Z stepper's position and
 *     the clock are kept, the last 64; when the swap pin reads low one more is kept and it stops.
 * Klipper's side (Creality's prtouch_v3_wrapper) finds the touch in the gauges' record and the Z
 * position at that moment in the motor's.
 *
 * Learnt from the CFS-C line's chip files (bed0_110_G21, mcu0_120_G32: the command handlers and
 * the main loop's probe task) and from the Hi's notes (hi-prtouch-v3.md: the same code), nothing
 * copied.  Per reading of a gauge (64-long records, newest last):
 *   high pass (ned_hftr): a line of 21 is fed from the raw reading 43 back; its 16 oldest are
 *     summed, its newest five are trimmed to the one nearest the 16th; filtered = reading -
 *     sum / 16;
 *   trim (ned_tftr): filtered[59] := whichever of filtered[59..63] is nearest filtered[58];
 *   low pass (|k| > 0.001, from the 6th reading): filtered[59] = k f[59] + (1 - k) f[58];
 *   touched (from the lmt_dead-th reading, at least 64): a = filtered[59..63], a[1] and a[2] each
 *     the nearest of the three after it; all negated if filtered[0] > filtered[63]; a[4] >= a[3]
 *     >= a[2], a[2] >= min_hold, a[3] >= min_hold + add_hold, a[4] >= min_hold + 2 add_hold, and
 *     no filtered[0..60] above a[2].
 * The records go out packed (pr3_pack: a count, two bits of length per value, then each value's
 * difference from the one before in 1 to 4 bytes), as many as fit in about 41 bytes a message.
 *
 * The Hi's generation of this code (the Hi, the K2 family: the probe code that says "71" of
 * itself; known here by its dictionary, which has config_prtouch_apax and none of the CFS-C
 * line's motor tunes) has one gauge, in the nozzle, on a CS1237 that converts 1280 times a
 * second, and reads it as fast as it converts.  The board has that converter at its pins only,
 * so the model reads it as the firmware does, pulse by pulse (hi-prtouch-v3.md, from the Hi's
 * noz0_110_G30): ready is the data line low with the clock low (after 5 ms it is read anyway);
 * 27 pulses, the line looked at while the clock is high, the first 24 the reading.  At every
 * start the setting (cfg_regs) is written and read back until it comes back the same: 29 pulses
 * (they give a reading too), seven bits of command (0x65 write, 0x56 read) put on the line by
 * the chip, a pulse, the eight bits either way, a pulse - with 120 ms in place of the 5.
 * Looked at every KS_PR3_LOOK_US here (the firmware: every pass of its main loop).
 *   A start with min_hold equal to max_hold is a stream (read in the SPARKX i7's noz0_110_G30-noz0_026; its Klipper
 * starts one after homing X and Y, "strain gauge dynamic detection", and with the nozzle's wipe): nothing is filtered,
 * kept or tested; each reading and its clock go into a packed list, and when the two lists come to more than 41 bytes
 * they are sent as resault_prtouch_pres with buf_len 63 and idx and len 0 - nine readings a message on the i7.
 *
 * None of this firmware is published as source.  Creality's Klipper releases for the Hi and the
 * K2 family (github.com/CrealityOfficial/Hi_Klipper and K2_Series_Klipper) have it compiled -
 * src/prtouch_v3.o, with its names and debug information - beside src/prtouch_v3_compile.c,
 * which declares the commands and "PRTOUCH_V3_VERSION 71"; Klipper's side is compiled as well
 * (klippy/extras/prtouch_v3_wrapper.cpython-39.so).  The model is from the chips' shipped
 * firmware read as data and from recordings; the published object was not compared with it.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/* the responses this family sends, as the firmware's dictionary has them */
KS_RESPONSE(KR_ACK_PRTOUCH, "ack_prtouch oid=%c err=%c expar0=%u expar1=%u");
KS_RESPONSE(KR_PR3_PRES, "resault_prtouch_pres oid=%c tri_chxs=%c buf_len=%c ch=%c idx=%c len=%c ticks=%.*s datas=%.*s");
KS_RESPONSE(KR_PR3_STEP, "resault_prtouch_step oid=%c buf_len=%c idx=%c len=%c ticks=%.*s datas=%.*s");
KS_RESPONSE(KR_PR3_STEP_CNT, "resault_prtouch_step_cnt oid=%c cnt_x=%i cnt_y=%i cnt_z=%i");

#define KS_PR3_LEN      64
#define KS_PR3_VERSION  0x54            /* what this firmware's probe code says of itself (stop's expar1) */
/*
 * How often the gauge is looked at: chosen.  The firmware looks at every pass of its main loop and finds a conversion
 * some 18 us after it is ready: the emulated chip's records have a reading every 818 us.  Seen with this model on a
 * K2: a reading every 800 us on average (the board's converter's own pace in the chip's time), 774, 817 or 860 us
 * apart - 2 % more readings a second than the emulated chip gives.
 */
#define KS_PR3_LOOK_US  43
#define KS_PR3_VERSION_HI 0x47          /* ... and the Hi's generation's */

/* a packed list as it is made (ks_pack_add(), ks_pack_out()) */
typedef struct KsPack {
    int32_t last;
    int n, used, size;                  /* values; bytes of differences; what it comes to (the message's length) */
    uint8_t lens[KS_PR3_LEN / 4 + 1];
    uint8_t data[KS_PR3_LEN * 4];
} KsPack;

struct KsPr3 {
    /* the gauges' half */
    int nch, swap_pin;
    struct {
        int clk, sdo;
        uint32_t tick[KS_PR3_LEN];
        int32_t src[KS_PR3_LEN], ftr[KS_PR3_LEN];
        int32_t line[21];               /* the high pass's line */
        int32_t sum;
        uint32_t count;
        uint64_t last_read, not_before;
        uint8_t readback;               /* by_pins: the converter's setting as last read back; */
        uint32_t tries;                 /* ... how many accesses the handshake has had */
        KsPack st, sd;                  /* a stream's message as it fills: the readings' clocks, the readings */
    } ch[4];
    bool run;
    bool by_pins;                       /* the Hi's generation: a CS1237 read pulse by pulse (ks_pr3_cs1237()) */
    uint8_t cfg_regs, tftr, tri_chxs;
    uint32_t acq, hftr, dead;
    float k;
    int32_t min_hold, max_hold, add_hold;
    /* the motor's half */
    int stepper[3], step_swap;
    bool srun;
    uint32_t aqc;
    uint64_t last;
    uint32_t stick[KS_PR3_LEN];
    int32_t sdata[KS_PR3_LEN];
};

/* either half of the probe is an oid of its own, each with the whole of struct KsPr3 */
KS_KIND(KO_PRES3, NULL, NULL, sizeof(struct KsPr3));
KS_KIND(KO_STEP3, NULL, NULL, sizeof(struct KsPr3));
#define ks_pr3(o)   ((struct KsPr3 *)(o)->x)

static KsObj *ks_pr3_obj(KSim *k, int64_t oid, const KsKind *kind, bool make)
{
    /* config_prtouch_pres comes once a gauge, on the same oid */
    if (make && !(oid >= 0 && oid < k->noid && k->oid[oid] && k->oid[oid]->kind == kind)) {
        return ks_obj_new(k, oid, kind);
    }
    return ks_obj(k, oid, kind);
}

static void ks_pr3_ack(KSim *k, int oid, int64_t expar0, int64_t expar1)
{
    KS_SEND(k, KR_ACK_PRTOUCH, oid, 0, expar0, expar1);
}

/* ---- packing ---- */

static void ks_pack_add(KsPack *p, int32_t v)
{
    int32_t d = (int32_t)((uint32_t)v - (uint32_t)p->last);
    int bytes = d >= -128 && d <= 127 ? 1 : d >= -32768 && d <= 32767 ? 2 : d >= -8388608 && d <= 8388607 ? 3 : 4, i;

    if ((uint32_t)v == 0x80000000u || p->n >= KS_PR3_LEN) {
        return;                         /* (the firmware's "no reading") */
    }
    for (i = 0; i < bytes; i++) {
        p->data[p->used + i] = (uint32_t)d >> (8 * i);
    }
    p->lens[p->n >> 2] |= (bytes - 1) << ((p->n & 3) * 2);
    p->used += bytes;
    p->size = p->used + 2 + (p->n >> 2);
    p->last = v;
    p->n++;
}

/* the count, the length bytes (the first four values' last), the differences */
static int ks_pack_out(const KsPack *p, uint8_t *out)
{
    int h = (p->n + 3) / 4, i, n = 0;

    if (!p->n) {
        return 0;
    }
    out[n++] = p->n;
    for (i = h - 1; i >= 0; i--) {
        out[n++] = p->lens[i];
    }
    memcpy(out + n, p->data, p->used);
    return n + p->used;
}

/* a response with two strings of bytes (ticks, datas): v[] in the order of its format, the strings' places holding 0 and 1 */
static void ks_pr3_send(KSim *k, const KsRsp *which, const int64_t *v, const uint8_t *s0, int l0, const uint8_t *s1, int l1)
{
    const KsRspSlot *r = ks_rsp_slot(k, which);
    uint8_t m[KS_BLOCK_MAX + 16];
    int n, i;

    if (!r->have) {
        ks_send(k, which, v, NULL, 0);  /* (says so and stops) */
        return;
    }
    n = ks_put_vlq(m, r->id);
    for (i = 0; i < r->nargs; i++) {
        if (r->type[i] == 's') {
            bool first = r->from[i] >= 0 && v[r->from[i]] == 0;
            const uint8_t *s = first ? s0 : s1;
            int len = first ? l0 : l1;

            if (n + 1 + len > KS_BLOCK_MAX - 5) {
                len = KS_BLOCK_MAX - 5 - n - 1;
            }
            m[n++] = len;
            memcpy(m + n, s, len);
            n += len;
        } else {
            n += ks_put_vlq(m + n, r->from[i] >= 0 ? v[r->from[i]] : 0);
        }
    }
    ks_send_block(k, m, n);
}

/* entries idx.. of a record into one message: as many as come to more than 41 bytes, that one included */
static int ks_pr3_pack(const uint32_t *ticks, const int32_t *vals, int idx, int end, uint8_t *t_out, int *t_len, uint8_t *d_out, int *d_len)
{
    KsPack t = { 0 }, d = { 0 };
    int i = idx;

    for (; i < end; i++) {
        ks_pack_add(&t, ticks[i]);
        ks_pack_add(&d, vals[i]);
        if (t.size + d.size > 41) {
            break;
        }
    }
    ks_pack_out(&t, t_out);
    ks_pack_out(&d, d_out);
    *t_len = t.size;
    *d_len = d.size;
    return i - idx + 1;
}

/* ---- the gauges' half ---- */

static void ks_pr3_swap(KSim *k, KsObj *o, int level)
{
    k->hw.pin_out(k->hw.opaque, ks_pr3(o)->swap_pin, level);
}

static int32_t ks_pr3_nearest(const int32_t *v, int n, int32_t to)
{
    int32_t best = v[0];
    uint32_t bd = UINT32_MAX;
    int i;

    for (i = 0; i < n; i++) {
        int64_t d = (int64_t)v[i] - to;
        uint32_t ad = d < 0 ? -d : d;

        if (ad < bd) {
            bd = ad;
            best = v[i];
        }
    }
    return best;
}

/* gauge c's records and state emptied, as a start does (its pins stay) */
static void ks_pr3_clear(struct KsPr3 *p, int c)
{
    int clk = p->ch[c].clk, sdo = p->ch[c].sdo;

    memset(&p->ch[c], 0, sizeof(p->ch[c]));
    p->ch[c].clk = clk;
    p->ch[c].sdo = sdo;
}

/* one reading of gauge c: filtered, kept, tested; true: it says "touched" */
static bool ks_pr3_reading(KSim *k, struct KsPr3 *p, int c, int32_t v)
{
    __typeof__(p->ch[0]) *g = &p->ch[c];
    int32_t a[5];
    int i;

    memmove(g->tick, g->tick + 1, (KS_PR3_LEN - 1) * sizeof(g->tick[0]));
    memmove(g->src, g->src + 1, (KS_PR3_LEN - 1) * sizeof(g->src[0]));
    memmove(g->ftr, g->ftr + 1, (KS_PR3_LEN - 1) * sizeof(g->ftr[0]));
    g->tick[63] = (uint32_t)k->now;
    g->src[63] = g->ftr[63] = v;
    g->count++;
    if (p->hftr) {
        int32_t old = g->line[0];

        memmove(g->line, g->line + 1, 20 * sizeof(g->line[0]));
        g->line[20] = g->src[20];
        g->sum = g->sum - old + g->line[15];
        g->line[16] = ks_pr3_nearest(g->line + 16, 5, g->line[15]);
        g->ftr[63] -= g->sum / 16;
    }
    if (p->tftr) {
        g->ftr[59] = ks_pr3_nearest(g->ftr + 59, 5, g->ftr[58]);
    }
    if ((p->k > 0.001f || p->k < -0.001f) && g->count > 5) {
        g->ftr[59] = (int32_t)((float)g->ftr[58] * (1.0f - p->k) + (float)g->ftr[59] * p->k);
    }
    if (g->count < p->dead || p->min_hold == p->max_hold) {
        return false;
    }
    memcpy(a, g->ftr + 59, sizeof(a));
    for (i = 0; i < 2; i++) {
        a[i + 1] = ks_pr3_nearest(a + i + 1, 3, a[i]);
    }
    if (g->ftr[0] > g->ftr[63]) {
        for (i = 0; i < 5; i++) {
            a[i] = -a[i];
        }
    }
    if (!(a[4] >= a[3] && a[3] >= a[2] && a[4] >= p->min_hold + 2 * p->add_hold && a[3] >= p->min_hold + p->add_hold && a[2] >= p->min_hold)) {
        return false;
    }
    for (i = 0; i <= 60; i++) {
        if (g->ftr[i] > a[2]) {
            return false;
        }
    }
    return true;
}

/* ---- the Hi's generation: the CS1237 at the pins ---- */

/* does this firmware have the Hi's generation of the probe code? (its dictionary: config_prtouch_apax, and no control_step_freq) */
static bool ks_pr3_hi(const KSim *k)
{
    bool apax = false, tunes = false;
    int id;

    for (id = 0; id < KS_IDS; id++) {
        if (k->cmd[id].known) {
            apax |= !strcmp(k->cmd[id].name, "config_prtouch_apax");
            tunes |= !strcmp(k->cmd[id].name, "control_step_freq");
        }
    }
    return apax && !tunes;
}

/* a clock pulse; the data line as it is while the clock is high, or (after_fall) once it is low again */
static int ks_pr3_pulse(KSim *k, int clk, int sdo, bool after_fall)
{
    int level;

    ks_pin_out(k, clk, 1);
    level = k->hw.pin_in(k->hw.opaque, sdo) > 0;
    ks_pin_out(k, clk, 0);
    return after_fall ? k->hw.pin_in(k->hw.opaque, sdo) > 0 : level;
}

/* a pulse with the chip's own bit on the data line (the converter takes it as the clock falls) */
static void ks_pr3_pulse_out(KSim *k, int clk, int sdo, int bit)
{
    ks_pin_out(k, clk, 1);
    ks_pin_out(k, sdo, bit);
    ks_pin_out(k, clk, 0);
}

enum { KS_CS_READ, KS_CS_WRITE, KS_CS_READBACK };

/* an access to gauge c's CS1237: false: nothing ready (and no reading); else its reading, and (KS_CS_READBACK) the setting read back */
static bool ks_pr3_cs1237(KSim *k, struct KsPr3 *p, int c, int what, uint8_t cfg, int32_t *v)
{
    __typeof__(p->ch[0]) *g = &p->ch[c];
    int pulses = what == KS_CS_READ ? 27 : 29, command = what == KS_CS_WRITE ? 0x65 : 0x56, i;
    uint32_t bits = 0;

    if (k->pin_level[g->clk & 0xff]) {
        ks_pin_out(k, g->clk, 0);
    }
    if (k->hw.pin_in(k->hw.opaque, g->sdo) > 0 && k->now - g->last_read < ks_us(k, what == KS_CS_READ ? 5000 : 120000)) {
        return false;
    }
    g->last_read = k->now;
    for (i = 0; i < pulses; i++) {
        bits = bits << 1 | ks_pr3_pulse(k, g->clk, g->sdo, false);
    }
    bits = bits >> (pulses - 24) & 0xffffff;
    *v = (int32_t)(bits ^ 0x800000) - 0x800000;
    if (what == KS_CS_READ) {
        return true;
    }
    ks_pin_out(k, g->sdo, 0);           /* the line is the chip's */
    for (i = 6; i >= 0; i--) {
        ks_pr3_pulse_out(k, g->clk, g->sdo, command >> i & 1);
    }
    ks_pr3_pulse(k, g->clk, g->sdo, false);
    if (what == KS_CS_WRITE) {
        for (i = 7; i >= 0; i--) {
            ks_pr3_pulse_out(k, g->clk, g->sdo, cfg >> i & 1);
        }
        k->hw.pin_input(k->hw.opaque, g->sdo, 1);
    } else {
        k->hw.pin_input(k->hw.opaque, g->sdo, 1);
        g->readback = 0;
        for (i = 7; i >= 0; i--) {
            g->readback |= ks_pr3_pulse(k, g->clk, g->sdo, true) << i;
        }
    }
    ks_pr3_pulse(k, g->clk, g->sdo, false);
    return true;
}

/* gauge c looked at once, as a pass of the firmware's main loop does: the handshake's accesses until the setting (cfg) has come back, then plain reads */
static bool ks_pr3_look(KSim *k, struct KsPr3 *p, int c, uint8_t cfg, int32_t *v)
{
    __typeof__(p->ch[0]) *g = &p->ch[c];
    bool have;

    if (g->readback == cfg) {
        return ks_pr3_cs1237(k, p, c, KS_CS_READ, cfg, v);
    }
    have = ks_pr3_cs1237(k, p, c, g->tries & 1 ? KS_CS_READBACK : KS_CS_WRITE, cfg, v);
    /*
     * The firmware counts every pass that gave anything but a reading of exactly 0, "nothing ready" included, and
     * so writes or reads back as the count happens to stand when a conversion is ready.  Here only the accesses
     * made are counted: this model looks at a steady pace, 16 looks to a conversion, and would write for ever.
     */
    if (have && *v != 0) {
        g->tries++;
    }
    return have;
}

/* every millisecond while a probing runs: the gauges whose conversion is ready are read */
static void ks_pr3_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    struct KsPr3 *p = ks_pr3(o);
    uint8_t hit = 0;
    int c;

    if (!p->run) {
        return;
    }
    if (p->by_pins) {
        ks_timer_set(k, tm, tm->t + ks_us(k, KS_PR3_LOOK_US));
        for (c = 0; c < p->nch; c++) {
            int32_t v;

            if (!ks_pr3_look(k, p, c, p->cfg_regs, &v)) {
                continue;
            }
            if (p->min_hold == p->max_hold) {
                /* a stream: the reading and its clock into the message that is filling; sent when it is full */
                ks_pack_add(&p->ch[c].st, (int32_t)(uint32_t)k->now);
                ks_pack_add(&p->ch[c].sd, v);
                if (p->ch[c].st.size + p->ch[c].sd.size > 41) {
                    uint8_t t[sizeof(p->ch[c].st.data) + 20], d[sizeof(p->ch[c].sd.data) + 20];
                    int tl = ks_pack_out(&p->ch[c].st, t), dl = ks_pack_out(&p->ch[c].sd, d);

                    ks_pr3_send(k, KR_PR3_PRES, (const int64_t[]){ o->oid, p->tri_chxs, KS_PR3_LEN - 1, c, 0, 0, 0, 1 }, t, tl, d, dl);
                    memset(&p->ch[c].st, 0, sizeof(p->ch[c].st));
                    memset(&p->ch[c].sd, 0, sizeof(p->ch[c].sd));
                }
                continue;
            }
            p->tri_chxs = 0;
            if (ks_pr3_reading(k, p, c, v)) {
                p->tri_chxs = 1 << c;
                hit |= 1 << c;
            }
        }
        if (hit) {
            p->run = false;
            ks_pr3_swap(k, o, 0);
        }
        return;
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, 1000));
    for (c = 0; c < p->nch && k->hw.gauge; c++) {
        int32_t v;

        /* (no gauge read sooner than 6 ms after its last) */
        if (k->now - p->ch[c].last_read < ks_us(k, 6000) || k->now < p->ch[c].not_before ||
            !k->hw.gauge(k->hw.opaque, p->ch[c].clk, p->ch[c].sdo, NULL)) {
            continue;
        }
        k->hw.gauge(k->hw.opaque, p->ch[c].clk, p->ch[c].sdo, &v);
        p->ch[c].last_read = k->now;
        p->tri_chxs = 0;
        if (ks_pr3_reading(k, p, c, v)) {
            p->tri_chxs = 1 << c;
            hit |= 1 << c;
        }
    }
    if (hit) {
        p->run = false;
        ks_pr3_swap(k, o, 0);
    }
}

static void ks_config_prtouch_pres(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_pr3_obj(k, a[0], KO_PRES3, true);
    struct KsPr3 *p;

    if (!o) {
        return;
    }
    p = ks_pr3(o);
    if (a[1] < 0 || a[1] > 3) {
        ks_shutdown(k, "Max of 4 sensors");
        return;
    }
    o->tm.fn = ks_pr3_event;
    p->ch[a[1]].clk = a[3];
    p->ch[a[1]].sdo = a[4];
    if (a[1] + 1 > p->nch) {
        p->nch = a[1] + 1;
    }
    p->swap_pin = a[2];
    p->by_pins = ks_pr3_hi(k);
    ks_pr3_swap(k, o, 1);
    if (p->by_pins) {
        ks_pin_out(k, a[3], 1);         /* (the clock high until the first probing: the converter sleeps) */
    } else {
        k->hw.pin_out(k->hw.opaque, a[3], 0);
    }
    k->hw.pin_input(k->hw.opaque, a[4], 1);
    ks_pr3_ack(k, o->oid, 0, 0);
}

static void ks_start_prtouch_pres(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_pr3_obj(k, a[0], KO_PRES3, false);
    struct KsPr3 *p;
    int c;

    if (!o) {
        return;
    }
    p = ks_pr3(o);
    p->cfg_regs = a[1];
    p->acq = a[2];
    p->tftr = a[3];
    p->hftr = a[4];
    p->k = (float)a[5] / 1000.0f;
    p->min_hold = a[6];
    p->max_hold = a[7];
    p->add_hold = a[8];
    p->dead = a[9] < KS_PR3_LEN ? KS_PR3_LEN : a[9];
    p->tri_chxs = 0;
    for (c = 0; c < 4; c++) {
        ks_pr3_clear(p, c);
        p->ch[c].last_read = p->by_pins ? 0 : k->now;       /* (by_pins: as the firmware's memory is, all 0) */
        /*
         * The gauges' converters run each on its own clock, so their readings come at their own
         * moments, and the firmware reads each as it is ready: rarely two in one pass of its main
         * loop.  That matters - every reading clears the "which gauge touched" that Klipper asks
         * for afterwards, so a touch by one gauge read in the same pass as another's reading that
         * does not touch is lost (the probe is then thrown out and repeated).  The simulated
         * converters keep the same rate and all four are ready at a probing's start: their first
         * readings (6 ms after the start, as the firmware's) are taken a quarter of a conversion
         * (80 a second) apart, and so are the rest.
         */
        p->ch[c].not_before = k->now + ks_us(k, 6000 + 3125.0 * c);
    }
    p->run = p->acq != 0;
    ks_pr3_swap(k, o, 1);
    if (p->run) {
        ks_timer_set(k, &o->tm, k->now + ks_us(k, p->by_pins ? KS_PR3_LOOK_US : 1000));
    }
    ks_pr3_ack(k, o->oid, KS_PR3_LEN, 0);
}

static void ks_stop_prtouch_pres(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_pr3_obj(k, a[0], KO_PRES3, false);

    if (!o) {
        return;
    }
    ks_pr3(o)->run = false;
    ks_timer_del(k, &o->tm);
    ks_pr3_ack(k, o->oid, 0, ks_pr3(o)->by_pins ? KS_PR3_VERSION_HI : KS_PR3_VERSION);
    ks_pr3_swap(k, o, !!a[1]);
}

static void ks_read_prtouch_pres(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_pr3_obj(k, a[0], KO_PRES3, false);
    struct KsPr3 *p;
    uint8_t t[KS_PR3_LEN * 5 + 20], d[KS_PR3_LEN * 5 + 20];
    int tl = 0, dl = 0, len = 1, ch = a[2] & 3, idx = a[3], end = a[3] + a[4];

    if (!o) {
        return;
    }
    p = ks_pr3(o);
    if (a[1] > 1) {
        /* only whether it triggered, and which gauge */
        ks_pr3_send(k, KR_PR3_PRES, (const int64_t[]){ o->oid, p->tri_chxs, KS_PR3_LEN, 0, 0, 0, 0, 1 }, NULL, 0, NULL, 0);
        return;
    }
    if (end > KS_PR3_LEN) {
        end = KS_PR3_LEN;
    }
    if (idx < end) {
        len = ks_pr3_pack(p->ch[ch].tick, a[1] ? p->ch[ch].src : p->ch[ch].ftr, idx, end, t, &tl, d, &dl);
    }
    ks_pr3_send(k, KR_PR3_PRES, (const int64_t[]){ o->oid, p->tri_chxs, KS_PR3_LEN, a[2], idx, len, 0, 1 }, t, tl, d, dl);
}

/* ---- the motor's half ---- */

static int32_t ks_pr3_zpos(KSim *k, struct KsPr3 *p)
{
    int z = p->stepper[2];

    return z >= 0 && z < k->noid && k->oid[z] && k->oid[z]->kind == KO_STEPPER ? (int32_t)k->oid[z]->u.st.pos : 0;
}

static void ks_pr3_note(KSim *k, struct KsPr3 *p)
{
    memmove(p->stick, p->stick + 1, (KS_PR3_LEN - 1) * sizeof(p->stick[0]));
    memmove(p->sdata, p->sdata + 1, (KS_PR3_LEN - 1) * sizeof(p->sdata[0]));
    p->stick[63] = (uint32_t)k->now;
    p->sdata[63] = ks_pr3_zpos(k, p);
}

/* the main loop's look at the swap pin (every 50 us here) and the record every aqc_tick */
static void ks_pr3_step_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    struct KsPr3 *p = ks_pr3(o);
    bool low;

    if (!p->srun) {
        return;
    }
    low = !k->hw.pin_in(k->hw.opaque, p->step_swap);
    if (k->now - p->last >= p->aqc) {
        p->last = k->now;
        ks_pr3_note(k, p);
    } else if (low) {
        ks_pr3_note(k, p);
    }
    if (low) {
        p->srun = false;
        return;
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, 50));
}

static void ks_config_prtouch_step(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_pr3_obj(k, a[0], KO_STEP3, true);
    struct KsPr3 *p;

    if (!o) {
        return;
    }
    p = ks_pr3(o);
    o->tm.fn = ks_pr3_step_event;
    p->stepper[0] = a[1];
    p->stepper[1] = a[2];
    p->stepper[2] = a[3];
    p->step_swap = a[4];
    k->hw.pin_input(k->hw.opaque, a[4], 1);
    ks_pr3_ack(k, o->oid, 0, 0);
}

static void ks_start_prtouch_step(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_pr3_obj(k, a[0], KO_STEP3, false);
    struct KsPr3 *p;

    if (!o) {
        return;
    }
    p = ks_pr3(o);
    p->aqc = a[1];
    memset(p->stick, 0, sizeof(p->stick));
    memset(p->sdata, 0, sizeof(p->sdata));
    p->last = k->now;
    p->srun = p->aqc != 0;
    if (p->srun) {
        ks_timer_set(k, &o->tm, k->now + ks_us(k, 50));
    }
    ks_pr3_ack(k, o->oid, 0, 0);
}

static void ks_stop_prtouch_step(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_pr3_obj(k, a[0], KO_STEP3, false);

    if (!o) {
        return;
    }
    ks_pr3(o)->srun = false;
    ks_timer_del(k, &o->tm);
    ks_pr3_ack(k, o->oid, !!k->hw.pin_in(k->hw.opaque, ks_pr3(o)->step_swap), ks_pr3_hi(k) ? KS_PR3_VERSION_HI : KS_PR3_VERSION);
}

static void ks_read_prtouch_step(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_pr3_obj(k, a[0], KO_STEP3, false);
    uint8_t t[KS_PR3_LEN * 5 + 20], d[KS_PR3_LEN * 5 + 20];
    int tl = 0, dl = 0, len = 1, idx = a[1], end = a[1] + a[2];

    if (!o) {
        return;
    }
    if (end > KS_PR3_LEN) {
        end = KS_PR3_LEN;
    }
    if (idx < end) {
        len = ks_pr3_pack(ks_pr3(o)->stick, ks_pr3(o)->sdata, idx, end, t, &tl, d, &dl);
    }
    ks_pr3_send(k, KR_PR3_STEP, (const int64_t[]){ o->oid, KS_PR3_LEN, idx, len, 0, 1 }, t, tl, d, dl);
}

static void ks_cont_prtouch_step(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_pr3_obj(k, a[0], KO_STEP3, false);
    int64_t cnt[3] = { 0, 0, 0 };
    int i;

    if (!o) {
        return;
    }
    for (i = 0; i < 3; i++) {
        int s = ks_pr3(o)->stepper[i];

        if (s >= 0 && s < k->noid && k->oid[s] && k->oid[s]->kind == KO_STEPPER) {
            /* the Hi's generation says the steps its stepper's move still has to make (0: it stands; Klipper waits for that) */
            cnt[i] = ks_pr3_hi(k) ? (int32_t)k->oid[s]->u.st.left : (int32_t)k->oid[s]->u.st.pos;
        }
    }
    KS_SEND(k, KR_PR3_STEP_CNT, o->oid, cnt[0], cnt[1], cnt[2]);
}

/* ---- the tunes on the motors ([motor_music]: the chip steps the motors of an axis itself, at a pitch) ---- */

#define KS_PR3_DEBUG_VERSION 71         /* what these handlers' debug lines say of themselves */

static void ks_set_step_pin_num(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    /* how many motors each axis has: kept by the firmware for the tunes */
}

static void ks_add_step_motor(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    if (ks_have(k, KR_DEBUG_PRTOUCH)) {
        KS_SEND(k, KR_DEBUG_PRTOUCH, a[0], KS_PR3_DEBUG_VERSION, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
}

/* a tone: step_cnt steps step_us apart (in tenths of a microsecond, as it looks), the direction
 * turned every dir_swit steps - the motors hum and stay where they are.  Not played here: the
 * simulated motors make no sound, and the axis does not move. */
static void ks_control_step_freq(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    if (ks_have(k, KR_DEBUG_PRTOUCH)) {
        KS_SEND(k, KR_DEBUG_PRTOUCH, a[0], KS_PR3_DEBUG_VERSION, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
}

/* the chip's clock ticks in time_us microseconds; the answer is a message of the command's own form */
static void ks_get_time_us(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    uint8_t m[16];
    int id, n;

    for (id = 0; id < KS_IDS; id++) {
        if (k->cmd[id].known && !strcmp(k->cmd[id].name, "get_time_us")) {
            break;
        }
    }
    if (id == KS_IDS) {
        return;
    }
    n = ks_put_vlq(m, id - KS_IDS / 2);         /* (the slots are KS_ID(id)) */
    n += ks_put_vlq(m + n, a[0]);
    n += ks_put_vlq(m + n, (uint32_t)((double)a[1] * k->freq / 1e6));
    ks_send_block(k, m, n);
}

/* ---- what this family registers ---- */

static KsRsp *const ks_prtouch3_rsps[] = {
    KR_ACK_PRTOUCH, KR_PR3_PRES, KR_PR3_STEP, KR_PR3_STEP_CNT,
    NULL
};

static const KsCmd ks_prtouch3_cmds[] = {
    { "set_step_pin_num x=%c y=%c z=%c", ks_set_step_pin_num },
    { "add_step_motor index=%c dir_pin=%u step_pin=%u dir_invert=%c step_invert=%c axis_index=%u", ks_add_step_motor },
    { "control_step_freq oid=%c dir=%c step_cnt=%u step_us=%u dir_swit=%u axis=%c", ks_control_step_freq },
    { "get_time_us oid=%c time_us=%u", ks_get_time_us },
    { "config_prtouch_pres oid=%c idx=%c swp_pin=%u clk_pin=%u sdo_pin=%u", ks_config_prtouch_pres },
    { "start_prtouch_pres oid=%c cfg_regs=%c acq_tick=%u ned_tftr=%c ned_hftr=%c ned_lftr=%u min_hold=%i max_hold=%i add_hold=%i lmt_dead=%u", ks_start_prtouch_pres },
    { "stop_prtouch_pres oid=%c sta_swap=%c", ks_stop_prtouch_pres },
    { "read_prtouch_pres oid=%c is_src=%c ch=%c idx=%c len=%c", ks_read_prtouch_pres },
    { "config_prtouch_step oid=%c oid_xstp=%u oid_ystp=%u oid_zstp=%u swp_pin=%u", ks_config_prtouch_step },
    { "start_prtouch_step oid=%c aqc_tick=%u", ks_start_prtouch_step },
    { "stop_prtouch_step oid=%c", ks_stop_prtouch_step },
    { "read_prtouch_step oid=%c idx=%c len=%c", ks_read_prtouch_step },
    { "cont_prtouch_step oid=%c", ks_cont_prtouch_step },
    { NULL }
};

KSIM_REGISTER(prtouch3, ks_prtouch3_cmds, ks_prtouch3_rsps, NULL);
