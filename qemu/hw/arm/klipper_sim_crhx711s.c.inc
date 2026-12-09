/*
 * Creality's own "hx711s" (klippy/extras/hx711s.py of its Nebula and K1 firmware), for a
 * simulated chip (klipper_sim_families.c.inc includes this).  The Ender-5 Max (F004) configures
 * it on its leveling board beside prtouch_v2, on the same four gauges; Kalico's command of the
 * same name (klipper_sim_kalico.c.inc) takes other arguments.
 *
 *   config_hx711s oid hx711_count            the gauges, at most 4
 *   add_hx711s oid index clk_pin sdo_pin     one gauge's clock and data pins
 *   query_hx711s oid times_read              read all of them together times_read times
 *   result_hx711s oid vd it tr nt v0..v3     one reading of all
 *   debug_hx711s oid arg[0..3]               what config_ and add_hx711s were given, said back
 *
 * As the handler in Creality's K1 bed board program does (bed0_110_G21 builds 003 and 004, the
 * same code in both; read in its disassembly, the task at 0x0800795c - no code of it is here):
 *   - config_hx711s answers debug_hx711s (oid, count, 0, 0); more than 4 gauges: shutdown
 *     "Max of 4 hx711".  add_hx711s answers debug_hx711s (oid, index, clk_pin, sdo_pin); an
 *     index not below the count: shutdown "Set hx711 past maximum count".
 *   - query_hx711s keeps times_read and starts a timer 6.25 ms from now (450000 ticks of the
 *     chip's 72 MHz, a constant of the program), which then comes every 6.25 ms while readings
 *     are owed.  times_read 0 sends nothing.
 *   - at each of its turns: if any gauge has no conversion ready (its data line high), nothing;
 *     else all are clocked out together (24 bits and a 25th pulse) and result_hx711s is sent:
 *       vd  0, always;
 *       it  whole milliseconds from the END of the reading before - whichever query it belonged
 *           to; 0 at power-on - to the START of this one, as a byte: past 255 it wraps, so a
 *           first reading carries the pause's length modulo 256.  (That is what Creality's host
 *           code drops a first reading for: "it" over 20.)  The clock is taken in 32 bits, as
 *           the program does;
 *       tr  times_read before this reading is counted: N for the first, 1 for the last;
 *       nt  the chip's clock at the start of the reading;
 *       v0..v3  the readings, 0 for a gauge not there.
 * Not from the program: how long the clocking-out takes (taken as nothing; some 0.2 ms on the
 * chip, which changes no "it").
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_CR_HX711S, "result_hx711s oid=%c vd=%c it=%c tr=%hu nt=%u v0=%i v1=%i v2=%i v3=%i");
KS_RESPONSE(KR_CR_HX711S_DEBUG, "debug_hx711s oid=%c arg[0]=%u arg[1]=%u arg[2]=%u arg[3]=%u");

#define KS_CRHX_POLL_US 6250        /* 450000 ticks at 72 MHz */

typedef struct KsCrHx {             /* Creality's hx711s: gauges read together on request */
    int n, clk[4], sdo[4];
    bool have[4];                   /* add_hx711s came for it */
    int left;                       /* readings still to send */
} KsCrHx;

KS_KIND(KO_CRHX, NULL, NULL, sizeof(KsCrHx));
#define ks_crhx(o)  ((KsCrHx *)(o)->x)

/* what the family keeps of a chip: the end of the last reading, its clock in 32 bits - 0 when the program starts */
typedef struct KsCrHxChip {
    uint32_t last;
} KsCrHxChip;

static KsFamily ks_family_crhx711s;
#define ks_crhx_chip(k) ((KsCrHxChip *)KS_STATE(k, crhx711s))

static void ks_crhx_start(KSim *k)
{
    ks_crhx_chip(k)->last = 0;
}

/* the program's "it": milliseconds between two 32-bit clocks, in its single-precision arithmetic, as a byte */
static int ks_crhx_it(KSim *k, uint32_t last, uint32_t now)
{
    uint64_t dt = now >= last ? (uint64_t)now - last : (uint64_t)now + 0xffffffffu - last;

    return (uint8_t)(uint32_t)((float)dt * 1000.0f / (float)k->freq);
}

/* every 6.25 ms while readings are owed: a reading when every gauge has a conversion */
static void ks_crhx_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsCrHx *h = ks_crhx(o);
    int32_t v[4] = { 0 };
    int i, it;

    if (h->left <= 0 || !k->hw.gauge) {
        return;
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, KS_CRHX_POLL_US));
    for (i = 0; i < h->n; i++) {
        if (h->have[i] && !k->hw.gauge(k->hw.opaque, h->clk[i], h->sdo[i], NULL)) {
            return;
        }
    }
    for (i = 0; i < h->n; i++) {
        if (h->have[i]) {
            k->hw.gauge(k->hw.opaque, h->clk[i], h->sdo[i], &v[i]);
        }
    }
    it = ks_crhx_it(k, ks_crhx_chip(k)->last, (uint32_t)k->now);
    ks_crhx_chip(k)->last = (uint32_t)k->now;
    KS_SEND(k, KR_CR_HX711S, o->oid, 0, it, h->left & 0xffff, (uint32_t)k->now, v[0], v[1], v[2], v[3]);
    if (--h->left <= 0) {
        ks_timer_del(k, tm);
    }
}

static void ks_cr_config_hx711s(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_CRHX);

    if (!o) {
        return;
    }
    if (a[1] < 0 || a[1] > 4) {
        ks_shutdown(k, "Max of 4 hx711");
        return;
    }
    o->tm.fn = ks_crhx_event;
    ks_crhx(o)->n = a[1];
    KS_SEND(k, KR_CR_HX711S_DEBUG, o->oid, a[0], a[1], 0, 0);
}

static void ks_cr_add_hx711s(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_CRHX);

    if (!o) {
        return;
    }
    if (a[1] < 0 || a[1] >= ks_crhx(o)->n) {
        ks_shutdown(k, "Set hx711 past maximum count");
        return;
    }
    ks_crhx(o)->clk[a[1]] = a[2];
    ks_crhx(o)->sdo[a[1]] = a[3];
    ks_crhx(o)->have[a[1]] = true;
    k->hw.pin_input(k->hw.opaque, a[3], 0);
    ks_pin_out(k, a[2], 0);
    KS_SEND(k, KR_CR_HX711S_DEBUG, o->oid, a[0], a[1], a[2], a[3]);
}

static void ks_cr_query_hx711s(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_CRHX);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    ks_crhx(o)->left = a[1];
    if (a[1] > 0) {
        ks_timer_set(k, &o->tm, k->now + ks_us(k, KS_CRHX_POLL_US));
    }
}

/* ---- what this family registers ---- */

static KsRsp *const ks_crhx711s_rsps[] = {
    KR_CR_HX711S,
    KR_CR_HX711S_DEBUG,
    NULL
};

static const KsCmd ks_crhx711s_cmds[] = {
    { "config_hx711s oid=%c hx711_count=%c", ks_cr_config_hx711s },
    { "add_hx711s oid=%c index=%c clk_pin=%u sdo_pin=%u", ks_cr_add_hx711s },
    { "query_hx711s oid=%c times_read=%hu", ks_cr_query_hx711s },
    { NULL }
};

KSIM_REGISTER(crhx711s, ks_crhx711s_cmds, ks_crhx711s_rsps, NULL, .state_size = sizeof(KsCrHxChip), .start = ks_crhx_start);
