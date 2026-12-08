/*
 * Creality's own "hx711s" (klippy/extras/hx711s.py of its Nebula and K1 firmware), for a
 * simulated chip (klipper_sim_families.c.inc includes this).  The Ender-5 Max (F004) configures
 * it on its leveling board beside prtouch_v2, on the same four gauges; Kalico's command of the
 * same name (klipper_sim_kalico.c.inc) takes other arguments.
 *
 *   config_hx711s oid hx711_count            the gauges, 1 to 4
 *   add_hx711s oid index clk_pin sdo_pin     one gauge's clock and data pins
 *   query_hx711s oid times_read              read all of them together times_read times (0: stop);
 *                                            each time all have a conversion ready one
 *   result_hx711s oid vd it tr nt v0..v3     is sent: v0..v3 the readings, nt the chip's clock then
 *
 * The meaning of vd, it and tr is not known from the firmware (its handler was not read). The host
 * drops a first reading whose vd is not 0 or whose it is over 20 (del_dirty), so they are sent as:
 * vd 0 (valid), it the milliseconds since the reading before (since the query for the first),
 * tr the readings still to come.  The host's only user on the Ender-5 Max is READ_HX711.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_CR_HX711S, "result_hx711s oid=%c vd=%c it=%c tr=%hu nt=%u v0=%i v1=%i v2=%i v3=%i");

typedef struct KsCrHx {             /* Creality's hx711s: gauges read together on request */
    int n, clk[4], sdo[4];
    int left;                       /* readings still to send */
    uint64_t last;                  /* the clock at the last reading (or the query) */
} KsCrHx;

KS_KIND(KO_CRHX, NULL, NULL, sizeof(KsCrHx));
#define ks_crhx(o)  ((KsCrHx *)(o)->x)

/* look every millisecond for all the gauges' conversions; a reading when all are there */
static void ks_crhx_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsCrHx *h = ks_crhx(o);
    int32_t v[4] = { 0 };
    uint64_t ms;
    int i;

    if (h->left <= 0 || !k->hw.gauge || !h->n) {
        return;
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, 1000));
    for (i = 0; i < h->n; i++) {
        if (!k->hw.gauge(k->hw.opaque, h->clk[i], h->sdo[i], NULL)) {
            return;
        }
    }
    for (i = 0; i < h->n; i++) {
        k->hw.gauge(k->hw.opaque, h->clk[i], h->sdo[i], &v[i]);
    }
    ms = (k->now - h->last) / (ks_us(k, 1000) ? ks_us(k, 1000) : 1);
    h->last = k->now;
    h->left--;
    KS_SEND(k, KR_CR_HX711S, o->oid, 0, ms > 255 ? 255 : (int64_t)ms, h->left, (uint32_t)k->now, v[0], v[1], v[2], v[3]);
    if (h->left <= 0) {
        ks_timer_del(k, tm);
    }
}

static void ks_cr_config_hx711s(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_CRHX);

    if (o) {
        o->tm.fn = ks_crhx_event;
        ks_crhx(o)->n = a[1] > 0 && a[1] <= 4 ? a[1] : 0;
    }
}

static void ks_cr_add_hx711s(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_CRHX);

    if (!o || a[1] < 0 || a[1] >= ks_crhx(o)->n) {
        return;
    }
    ks_crhx(o)->clk[a[1]] = a[2];
    ks_crhx(o)->sdo[a[1]] = a[3];
    k->hw.pin_input(k->hw.opaque, a[3], 0);
    ks_pin_out(k, a[2], 0);
}

static void ks_cr_query_hx711s(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_CRHX);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    ks_crhx(o)->left = a[1];
    ks_crhx(o)->last = k->now;
    if (a[1] > 0) {
        ks_timer_set(k, &o->tm, k->now + ks_us(k, 1000));
    }
}

/* ---- what this family registers ---- */

static KsRsp *const ks_crhx711s_rsps[] = {
    KR_CR_HX711S,
    NULL
};

static const KsCmd ks_crhx711s_cmds[] = {
    { "config_hx711s oid=%c hx711_count=%c", ks_cr_config_hx711s },
    { "add_hx711s oid=%c index=%c clk_pin=%u sdo_pin=%u", ks_cr_add_hx711s },
    { "query_hx711s oid=%c times_read=%hu", ks_cr_query_hx711s },
    { NULL }
};

KSIM_REGISTER(crhx711s, ks_crhx711s_cmds, ks_crhx711s_rsps, NULL);
