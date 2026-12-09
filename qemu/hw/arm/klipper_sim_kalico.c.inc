/*
 * Klipper's newer commands, as Kalico's builds for the K1 family have them (SimpleAF's chips):
 * the load cell probe of the bed chip - four HX711s read together, their sum watched on the
 * chip while it homes, through an optional filter - and the newer form of a sensor's stream
 * ("sensor_bulk_data" / "sensor_bulk_status", which the ADXL345's stream uses there too).
 * Included by klipper_sim.c.inc; no QEMU in it.
 *
 * Written from the protocol: the dictionaries' command and response formats, and what the
 * host (Kalico's klippy/extras/hx711s.py, load_cell_probe.py) sends and expects of them -
 * nothing of the firmware's code is copied.
 *
 *   config_hx711s oid sensor_count gain_channel, add_hx711s oid index dout_pin sclk_pin
 *   query_hx711s oid rest_ticks    every rest_ticks the gauges are looked at; when all have a
 *                                  reading, one sample: each gauge's count, 4 bytes little-endian;
 *                                  as many whole samples as fit in 48 bytes go out as one
 *                                  sensor_bulk_data; rest_ticks 0: stop
 *   query_hx711s_status oid        sensor_bulk_status (clock, query_ticks, next_sequence,
 *                                  buffered bytes, possible_overflows)
 *   hx711s_attach_load_cell_probe  each sample's sum also goes to that probe
 *   config_hx71x oid gain_channel dout_pin sclk_pin, query_hx71x, query_hx71x_status,
 *   hx71x_attach_load_cell_probe   one HX711 alone (the Ender-3 V3 SE's gauge under
 *                                  SimpleAF, sensor_type hx711): the same stream, a sample is
 *                                  its one count
 *   config_load_cell_probe oid sos_filter_oid
 *   load_cell_probe_set_range      safety_counts_min/max, tare_counts, trigger_grams,
 *                                  grams_per_count (Q2: 29 fraction bits)
 *   load_cell_probe_home oid trsync_oid trigger_reason error_reason clock rest_ticks timeout:
 *                                  from `clock` on, each sample: outside the safety range ->
 *                                  the trsync is triggered with error_reason; the filtered force
 *                                  (count - tare) * grams_per_count at or beyond trigger_grams
 *                                  either way -> triggered with trigger_reason, the sample's clock
 *                                  kept.  A trigger_reason of 0 (the host's all-zero "clear")
 *                                  ends homing.
 *   load_cell_probe_query_state    load_cell_probe_state oid is_homing_trigger trigger_ticks
 *   config_sos_filter, sos_filter_set_section/_state/_active: a cascade of second-order
 *                                  sections, coefficients with coeff_int_bits integer bits and
 *                                  states in Q16 (done here in floating point)
 *   spi_set_sw_bus                 Kalico's name for spi_set_software_bus
 * Not modelled (clear error): the ADS1220 and ADS131M0x, spi_angle.
 */

/* the responses this family sends, as the firmware's dictionary has them */
KS_RESPONSE(KR_LCP_STATE, "load_cell_probe_state oid=%c is_homing_trigger=%c trigger_ticks=%u");

/* what the family keeps of its oids */
typedef struct KsHx {               /* HX711s read together (klipper_sim_kalico.c.inc) */
    int n, dout[4], sclk[4], lcp;
    uint32_t rest_ticks;
    uint16_t sequence;
    uint8_t data[48];
    int data_count;
} KsHx;

typedef struct KsLcp {               /* the load cell probe */
    int sos, trsync;
    bool homing, is_homing_trigger;
    uint8_t reason, error_reason;
    uint64_t home_clock;
    int32_t safety_min, safety_max, tare, grams_per_count;
    uint32_t trigger_grams, trigger_ticks;
} KsLcp;

typedef struct KsSos {               /* its filter: second-order sections */
    int max, n, int_bits;
    int32_t raw[4][5];
    double c[4][5], s[4][2];
} KsSos;

KS_KIND(KO_HX711S, NULL, NULL, sizeof(KsHx));
KS_KIND(KO_LCP, NULL, NULL, sizeof(KsLcp));
KS_KIND(KO_SOS, NULL, NULL, sizeof(KsSos));
#define ks_hx(o)    ((KsHx *)(o)->x)
#define ks_lcp(o)   ((KsLcp *)(o)->x)
#define ks_sos(o)   ((KsSos *)(o)->x)

#define KS_BULK_BYTES   48              /* a sensor_bulk_data's payload: whole samples, at most this */

/* the newer query_adxl345 (oid rest_ticks): no clock - it begins at once */
static void ks_query_adxl345_now(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_query_adxl345(k, (const int64_t[]){ a[0], (uint32_t)k->now, a[1] }, data, dlen);
}

/* ---- the load cell probe ---- */

static double ks_sos_run(KsObj *f, double x)
{
    int i;

    if (!f) {
        return x;
    }
    for (i = 0; i < ks_sos(f)->n; i++) {
        double *c = ks_sos(f)->c[i], *s = ks_sos(f)->s[i];
        double y = c[0] * x + s[0];

        s[0] = c[1] * x - c[3] * y + s[1];
        s[1] = c[2] * x - c[4] * y;
        x = y;
    }
    return x;
}

static void ks_lcp_trigger(KSim *k, KsObj *o, int reason)
{
    KsObj *ts = ks_lcp(o)->trsync >= 0 && ks_lcp(o)->trsync < k->noid ? k->oid[ks_lcp(o)->trsync] : NULL;

    ks_lcp(o)->homing = false;
    if (ts && ts->kind == KO_TRSYNC) {
        ks_trsync_trigger_now(k, ts, reason);
    }
}

/* a sample of the gauges' sum, taken at the chip's clock now */
static void ks_lcp_sample(KSim *k, KsObj *o, int64_t counts)
{
    KsObj *f = ks_lcp(o)->sos >= 0 && ks_lcp(o)->sos < k->noid && k->oid[ks_lcp(o)->sos] && k->oid[ks_lcp(o)->sos]->kind == KO_SOS ? k->oid[ks_lcp(o)->sos] : NULL;
    double force;

    force = ks_sos_run(f, (double)(counts - ks_lcp(o)->tare)) * ks_lcp(o)->grams_per_count / (double)(1u << 29);
    if (!ks_lcp(o)->homing || k->now < ks_lcp(o)->home_clock) {
        return;
    }
    if (counts < ks_lcp(o)->safety_min || counts > ks_lcp(o)->safety_max) {
        ks_lcp_trigger(k, o, ks_lcp(o)->error_reason);
        return;
    }
    if (fabs(force) >= ks_lcp(o)->trigger_grams) {
        ks_lcp(o)->trigger_ticks = (uint32_t)k->now;
        ks_lcp(o)->is_homing_trigger = true;
        ks_lcp_trigger(k, o, ks_lcp(o)->reason);
    }
}

static void ks_config_load_cell_probe(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_LCP);

    if (o) {
        ks_lcp(o)->sos = a[1];
        ks_lcp(o)->trsync = -1;
        ks_lcp(o)->safety_min = INT32_MIN;
        ks_lcp(o)->safety_max = INT32_MAX;
    }
}

static void ks_lcp_set_range(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LCP);

    if (o) {
        ks_lcp(o)->safety_min = (int32_t)a[1];
        ks_lcp(o)->safety_max = (int32_t)a[2];
        ks_lcp(o)->tare = (int32_t)a[3];
        ks_lcp(o)->trigger_grams = (uint32_t)a[4];
        ks_lcp(o)->grams_per_count = (int32_t)a[5];
    }
}

static void ks_lcp_home(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LCP);

    if (!o) {
        return;
    }
    if (!a[2]) {
        ks_lcp(o)->homing = false;            /* the host's "clear" after it has asked what happened */
        return;
    }
    ks_lcp(o)->trsync = a[1];
    ks_lcp(o)->reason = a[2];
    ks_lcp(o)->error_reason = a[3];
    ks_lcp(o)->home_clock = ks_clock64(k, a[4]);
    ks_lcp(o)->is_homing_trigger = false;
    ks_lcp(o)->trigger_ticks = 0;
    ks_lcp(o)->homing = true;
}

static void ks_lcp_query_state(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LCP);

    if (o) {
        KS_SEND(k, KR_LCP_STATE, o->oid, ks_lcp(o)->is_homing_trigger, ks_lcp(o)->trigger_ticks);
    }
}

static void ks_config_sos_filter(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_SOS);

    if (o) {
        ks_sos(o)->max = a[1] < 4 ? a[1] : 4;
        ks_sos(o)->int_bits = 2;
    }
}

static void ks_sos_set_section(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_SOS);
    int i;

    if (!o || a[1] < 0 || a[1] >= ks_sos(o)->max) {
        return;
    }
    for (i = 0; i < 5; i++) {
        ks_sos(o)->raw[a[1]][i] = (int32_t)a[2 + i];
    }
}

static void ks_sos_set_state(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_SOS);

    if (o && a[1] >= 0 && a[1] < ks_sos(o)->max) {
        ks_sos(o)->s[a[1]][0] = (int32_t)a[2] / (double)(1u << 15);
        ks_sos(o)->s[a[1]][1] = (int32_t)a[3] / (double)(1u << 15);
    }
}

static void ks_sos_set_active(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_SOS);
    int i, j;

    if (!o) {
        return;
    }
    ks_sos(o)->n = a[1] < ks_sos(o)->max ? a[1] : ks_sos(o)->max;
    ks_sos(o)->int_bits = a[2];
    for (i = 0; i < ks_sos(o)->n; i++) {
        for (j = 0; j < 5; j++) {
            ks_sos(o)->c[i][j] = ks_sos(o)->raw[i][j] / ldexp(1.0, 31 - ks_sos(o)->int_bits);
        }
    }
}

/* ---- four HX711s read together ---- */

static void ks_hx_send(KSim *k, KsObj *o)
{
    ks_send(k, KR_BULK_DATA, (const int64_t[]){ o->oid, ks_hx(o)->sequence, ks_hx(o)->data_count }, ks_hx(o)->data, ks_hx(o)->data_count);
    ks_hx(o)->data_count = 0;
    ks_hx(o)->sequence++;
}

static void ks_hx_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    int32_t v[4] = { 0 };
    int64_t sum = 0;
    int i;

    ks_timer_set(k, tm, tm->t + ks_hx(o)->rest_ticks);
    if (!k->hw.gauge || !ks_hx(o)->n) {
        return;
    }
    for (i = 0; i < ks_hx(o)->n; i++) {
        if (!k->hw.gauge(k->hw.opaque, ks_hx(o)->sclk[i], ks_hx(o)->dout[i], NULL)) {
            return;                     /* all are read together, when the last is ready */
        }
    }
    for (i = 0; i < ks_hx(o)->n; i++) {
        k->hw.gauge(k->hw.opaque, ks_hx(o)->sclk[i], ks_hx(o)->dout[i], &v[i]);
        sum += v[i];
        ks_hx(o)->data[ks_hx(o)->data_count++] = v[i];
        ks_hx(o)->data[ks_hx(o)->data_count++] = v[i] >> 8;
        ks_hx(o)->data[ks_hx(o)->data_count++] = v[i] >> 16;
        ks_hx(o)->data[ks_hx(o)->data_count++] = v[i] >> 24;
    }
    if (ks_hx(o)->data_count + 4 * ks_hx(o)->n > KS_BULK_BYTES) {
        ks_hx_send(k, o);
    }
    if (ks_hx(o)->lcp >= 0 && ks_hx(o)->lcp < k->noid && k->oid[ks_hx(o)->lcp] && k->oid[ks_hx(o)->lcp]->kind == KO_LCP) {
        ks_lcp_sample(k, k->oid[ks_hx(o)->lcp], sum);
    }
}

static void ks_config_hx711s(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_HX711S);

    if (o) {
        o->tm.fn = ks_hx_event;
        ks_hx(o)->n = a[1] > 0 && a[1] <= 4 ? a[1] : 0;
        ks_hx(o)->lcp = -1;
    }
}

static void ks_add_hx711s(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_HX711S);

    if (!o || a[1] < 0 || a[1] >= ks_hx(o)->n) {
        return;
    }
    ks_hx(o)->dout[a[1]] = a[2];
    ks_hx(o)->sclk[a[1]] = a[3];
    k->hw.pin_input(k->hw.opaque, a[2], 0);
    ks_pin_out(k, a[3], 0);
}

static void ks_query_hx711s(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_HX711S);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    ks_hx(o)->rest_ticks = a[1];
    ks_hx(o)->data_count = 0;
    ks_hx(o)->sequence = 0;
    if (a[1]) {
        ks_timer_set(k, &o->tm, k->now + a[1]);
    }
}

static void ks_query_hx711s_status(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_HX711S);

    if (o) {
        KS_SEND(k, KR_BULK_STATUS, o->oid, (uint32_t)k->now, (uint32_t)ks_us(k, 20), ks_hx(o)->sequence, ks_hx(o)->data_count, 0);
    }
}

static void ks_hx711s_attach(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_HX711S);

    if (o && ks_obj(k, a[1], KO_LCP)) {
        ks_hx(o)->lcp = a[1];
    }
}

/* ---- one HX711 alone: the same object with one gauge, under the single converter's command names ---- */

static void ks_config_hx71x(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_HX711S);

    if (o) {
        o->tm.fn = ks_hx_event;
        ks_hx(o)->n = 1;
        ks_hx(o)->lcp = -1;
        ks_hx(o)->dout[0] = a[2];
        ks_hx(o)->sclk[0] = a[3];
        k->hw.pin_input(k->hw.opaque, a[2], 0);
        ks_pin_out(k, a[3], 0);
    }
}

/* ---- what this family registers ---- */

static KsRsp *const ks_kalico_rsps[] = {
    KR_LCP_STATE,
    NULL
};

static const KsCmd ks_kalico_cmds[] = {
    { "spi_set_sw_bus oid=%c miso_pin=%u mosi_pin=%u sclk_pin=%u mode=%u pulse_ticks=%u", ks_spi_set_bus },
    { "query_adxl345 oid=%c rest_ticks=%u", ks_query_adxl345_now },
    { "config_hx711s oid=%c sensor_count=%c gain_channel=%c", ks_config_hx711s },
    { "add_hx711s oid=%c index=%c dout_pin=%u sclk_pin=%u", ks_add_hx711s },
    { "query_hx711s oid=%c rest_ticks=%u", ks_query_hx711s },
    { "query_hx711s_status oid=%c", ks_query_hx711s_status },
    { "hx711s_attach_load_cell_probe oid=%c load_cell_probe_oid=%c", ks_hx711s_attach },
    { "config_hx71x oid=%c gain_channel=%c dout_pin=%u sclk_pin=%u", ks_config_hx71x },
    { "query_hx71x oid=%c rest_ticks=%u", ks_query_hx711s },
    { "query_hx71x_status oid=%c", ks_query_hx711s_status },
    { "hx71x_attach_load_cell_probe oid=%c load_cell_probe_oid=%c", ks_hx711s_attach },
    { "config_load_cell_probe oid=%c sos_filter_oid=%c", ks_config_load_cell_probe },
    { "load_cell_probe_set_range oid=%c safety_counts_min=%i safety_counts_max=%i tare_counts=%i trigger_grams=%u grams_per_count=%i", ks_lcp_set_range },
    { "load_cell_probe_home oid=%c trsync_oid=%c trigger_reason=%c error_reason=%c clock=%u rest_ticks=%u timeout=%u", ks_lcp_home },
    { "load_cell_probe_query_state oid=%c", ks_lcp_query_state },
    { "config_sos_filter oid=%c max_sections=%c", ks_config_sos_filter },
    { "sos_filter_set_section oid=%c section_idx=%c sos0=%i sos1=%i sos2=%i sos3=%i sos4=%i", ks_sos_set_section },
    { "sos_filter_set_state oid=%c section_idx=%c state0=%i state1=%i", ks_sos_set_state },
    { "sos_filter_set_active oid=%c n_sections=%c coeff_int_bits=%c", ks_sos_set_active },
    { NULL }
};

KSIM_REGISTER(kalico, ks_kalico_cmds, ks_kalico_rsps, NULL);
