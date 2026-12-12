/*
 * I2C and the LDC1612 eddy-current sensor, as Klipper's (and Kalico's) firmware for the BTT
 * Eddy has them: the chip's I2C buses, a device on one by its address, and the LDC1612's own
 * commands - its readings streamed, and the chip watching them while Z homes on the coil.
 * Included by klipper_sim.c.inc; no QEMU in it.  The sensor itself (its registers, the coil
 * over the bed) is the board's (scribbler_ldc1612.h behind KsHw.i2c): what is modelled here is
 * what the firmware does with it, register reads and all, so the readings, their timing and
 * the trigger come out of the same sensor model as for the emulated chip.
 *
 * Written from the protocol: the dictionaries' command and response formats, what the host
 * (klippy/extras/bus.py, ldc1612.py, probe_eddy_current.py) sends and expects of them, and the
 * LDC1612's datasheet (SNOSCZ5) - nothing of the firmware's code is copied.
 *
 *   config_i2c oid                     a device on a bus
 *   i2c_set_bus oid i2c_bus rate address   which bus (the dictionary's i2c_bus enumeration; its
 *                                      pins are the config's BUS_PINS_<name>), the device's address
 *   i2c_set_sw_bus oid scl_pin sda_pin pulse_ticks address    (bit-banged: the pins themselves)
 *   i2c_write oid data                 bytes to the device; not acknowledged: "I2C START NACK"
 *   i2c_read oid reg read_len          the register's address written, then read_len bytes read:
 *                                      i2c_read_response oid response
 *   i2c_transfer oid write read_len    (Klipper v0.14 on, in place of the two above) the bytes written,
 *                                      then read_len read (0: a write alone): i2c_response oid
 *                                      i2c_bus_status response - not acknowledged is status 3 (START
 *                                      NACK) with no bytes, and the chip goes on: the host decides
 *   config_ldc1612 oid i2c_oid         (config_ldc1612_with_intb: the INTB line is not wired on the
 *                                      board's sensor - read as the sensor without it, by polling)
 *   query_ldc1612 oid rest_ticks       every rest_ticks a look: STATUS read (2 bytes at 0x18); if
 *                                      UNREADCONV0 (bit 3), DATA0_MSB and DATA0_LSB are read, a
 *                                      sample of 4 bytes (MSB first, as on the bus); 12 samples (48
 *                                      bytes - what fits in the firmware's 51) go out as one
 *                                      sensor_bulk_data; rest_ticks 0: stop
 *   query_status_ldc1612 oid           STATUS read: sensor_bulk_status oid clock (before the read)
 *                                      query_ticks (the read's time) next_sequence buffered (bytes
 *                                      held, plus 4 if a conversion is unread) possible_overflows
 *   ldc1612_setup_home oid clock threshold trsync_oid trigger_reason error_reason
 *                                      threshold 0: homing off.  Else from `clock` on, each sample:
 *                                      an error bit or over-range (above 0x0fffffff) -> the trsync
 *                                      triggered with error_reason; a reading above threshold (the
 *                                      coil nearer the bed) -> triggered with trigger_reason, the
 *                                      time of that look (after its reads) kept
 *   query_ldc1612_home_state oid       ldc1612_home_state oid homing trigger_clock
 * A look's reads take the bus's time (9 bit times a byte, at the bus's rate): the trigger's time
 * is when the last read is done, as on the chip.
 * Not modelled (the chip stops with an error naming the command): eddy-ng's *_ng commands, and Klipper
 * v0.14's homing on the coil through trigger_analog (ldc1612_attach_trigger_analog, trigger_analog_*),
 * which replaced ldc1612_setup_home there.
 */

/* the responses this family sends, as the firmware's dictionary has them */
KS_RESPONSE(KR_I2C_READ, "i2c_read_response oid=%c response=%*s");
KS_RESPONSE(KR_I2C_RESPONSE, "i2c_response oid=%c i2c_bus_status=%c response=%*s");
KS_RESPONSE(KR_LDC_HOME_STATE, "ldc1612_home_state oid=%c homing=%c trigger_clock=%u");

/* what the family keeps of its oids */
typedef struct KsI2c {               /* a device on an I2C bus (klipper_sim_ldc1612.c.inc) */
    int sda, scl, address;
    uint32_t rate;
} KsI2c;

typedef struct KsLdc {               /* the LDC1612 */
    int i2c, trsync;
    uint32_t rest_ticks, threshold, trigger_clock, read;
    uint64_t home_clock;
    uint16_t sequence;
    uint8_t data[48];
    int count;
    uint8_t homing, reason, error_reason;
} KsLdc;

KS_KIND(KO_I2C, NULL, NULL, sizeof(KsI2c));
KS_KIND(KO_LDC, NULL, NULL, sizeof(KsLdc));
#define ks_i2c(o)   ((KsI2c *)(o)->x)
#define ks_ldc(o)   ((KsLdc *)(o)->x)

/* ... and of a chip: its I2C buses by name - the i2c_bus enumeration's value, BUS_PINS_<name> ("gpio20,gpio21": SDA, SCL) */
typedef struct KsI2cBuses {
    struct {
        char name[16], pins[32];
        int value;
    } bus[24];
    int n;
} KsI2cBuses;

static KsFamily ks_family_ldc1612;
#define ks_i2c_buses(k)     ((KsI2cBuses *)KS_STATE(k, ldc1612))

#define KS_LDC_STATUS       0x18
#define KS_LDC_UNREADCONV0  0x08
#define KS_LDC_SAMPLE       4
#define KS_LDC_BULK         48          /* whole samples that fit in the firmware's 51 bytes */

/* ---- the I2C buses ---- */

/* the dictionary's i2c_bus enumeration and the config's BUS_PINS_<name>, as the dictionary is read (the family's dict hook) */
static void ks_i2c_leaf(KSim *k, int depth, char key[4][KS_JSON_TEXT], int index, const char *text, bool is_string)
{
    KsI2cBuses *b = ks_i2c_buses(k);
    const char *name;
    int i;

    if (depth == 3 && !strcmp(key[0], "enumerations") && !strcmp(key[1], "i2c_bus") && !is_string) {
        name = key[2];
    } else if (depth == 2 && !strcmp(key[0], "config") && !strncmp(key[1], "BUS_PINS_i2c", 12) && is_string) {
        name = key[1] + 9;
    } else {
        return;
    }
    for (i = 0; i < b->n && strcmp(b->bus[i].name, name); i++) {
    }
    if (i == b->n) {
        if (i == (int)(sizeof(b->bus) / sizeof(b->bus[0]))) {
            return;
        }
        memset(&b->bus[i], 0, sizeof(b->bus[i]));
        snprintf(b->bus[i].name, sizeof(b->bus[i].name), "%s", name);
        b->bus[i].value = -1;
        b->n++;
    }
    if (is_string) {
        snprintf(b->bus[i].pins, sizeof(b->bus[i].pins), "%s", text);
    } else {
        b->bus[i].value = atoi(text);
    }
}

static void ks_config_i2c(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_I2C);

    if (o) {
        ks_i2c(o)->sda = ks_i2c(o)->scl = -1;
        ks_i2c(o)->rate = 100000;
    }
}

static void ks_i2c_set_bus(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_I2C);
    KsI2cBuses *b = ks_i2c_buses(k);
    int i;

    if (!o) {
        return;
    }
    for (i = 0; i < b->n; i++) {
        const char *p = b->bus[i].pins;
        size_t l = strcspn(p, ",");

        if (b->bus[i].value != a[1] || !p[l]) {
            continue;
        }
        ks_i2c(o)->sda = ks_pin_number(k, p, l);              /* "gpio20,gpio21": SDA, then SCL */
        ks_i2c(o)->scl = ks_pin_number(k, p + l + 1, strlen(p + l + 1));
    }
    if (ks_i2c(o)->sda < 0 || ks_i2c(o)->scl < 0) {
        ks_shutdown(k, "Unsupported i2c bus");
        return;
    }
    ks_i2c(o)->rate = a[2] > 0 ? a[2] : 100000;
    ks_i2c(o)->address = a[3];
}

static void ks_i2c_set_sw_bus(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_I2C);

    if (o) {
        ks_i2c(o)->scl = a[1];
        ks_i2c(o)->sda = a[2];
        ks_i2c(o)->rate = a[3] > 0 ? (uint32_t)(k->freq / (2.0 * a[3])) : 100000;
        ks_i2c(o)->address = a[4];
    }
}

/* a transfer: `out` written, then (inlen > 0) inlen bytes read; false (and the chip shut down) if not acknowledged */
static bool ks_i2c_do(KSim *k, KsObj *o, const uint8_t *out, int outlen, uint8_t *in, int inlen)
{
    if (!k->hw.i2c || ks_i2c(o)->sda < 0 || !k->hw.i2c(k->hw.opaque, ks_i2c(o)->sda, ks_i2c(o)->scl, ks_i2c(o)->address, out, outlen, in, inlen)) {
        ks_shutdown(k, "I2C START NACK");
        return false;
    }
    return true;
}

/* how long that transfer keeps the bus, in the chip's ticks: 9 bit times a byte, the address once a direction */
static uint64_t ks_i2c_ticks(KSim *k, KsObj *o, int outlen, int inlen)
{
    int bits = 9 * (1 + outlen) + (inlen ? 9 * (1 + inlen) : 0) + 2;

    return (uint64_t)(bits * k->freq / ks_i2c(o)->rate + 0.5);
}

static void ks_i2c_write(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_I2C);

    if (o) {
        ks_i2c_do(k, o, data, dlen, NULL, 0);
    }
}

static void ks_i2c_read(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_I2C);
    uint8_t in[KS_BLOCK_MAX];
    int n = a[2] > (int64_t)sizeof(in) - 8 ? (int)sizeof(in) - 8 : (int)a[2];

    if (o && ks_i2c_do(k, o, data, dlen, in, n)) {
        ks_send(k, KR_I2C_READ, (const int64_t[]){ o->oid, n }, in, n);
    }
}

/* Klipper v0.14's one transfer: written, then read_len read; the bus's status in the answer, no shutdown */
static void ks_i2c_transfer(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_I2C);
    uint8_t in[KS_BLOCK_MAX];
    int n = a[2] > (int64_t)sizeof(in) - 9 ? (int)sizeof(in) - 9 : (int)a[2];
    bool ack;

    if (!o) {
        return;
    }
    ack = k->hw.i2c && ks_i2c(o)->sda >= 0 &&
          k->hw.i2c(k->hw.opaque, ks_i2c(o)->sda, ks_i2c(o)->scl, ks_i2c(o)->address, data, dlen, n ? in : NULL, n);
    if (!ack) {
        n = 0;
    }
    ks_send(k, KR_I2C_RESPONSE, (const int64_t[]){ o->oid, ack ? 0 : 3, n }, in, n);
}

/* ---- the LDC1612 ---- */

static KsObj *ks_ldc_bus(KSim *k, KsObj *o)
{
    int b = ks_ldc(o)->i2c;

    return b >= 0 && b < k->noid && k->oid[b] && k->oid[b]->kind == KO_I2C ? k->oid[b] : NULL;
}

/* a 16-bit register; *ticks += the bus's time */
static bool ks_ldc_reg(KSim *k, KsObj *o, uint8_t reg, uint8_t out[2], uint64_t *ticks)
{
    KsObj *bus = ks_ldc_bus(k, o);

    if (!bus || !ks_i2c_do(k, bus, &reg, 1, out, 2)) {
        return false;
    }
    *ticks += ks_i2c_ticks(k, bus, 1, 2);
    return true;
}

static void ks_ldc_send(KSim *k, KsObj *o)
{
    ks_send(k, KR_BULK_DATA, (const int64_t[]){ o->oid, ks_ldc(o)->sequence, ks_ldc(o)->count }, ks_ldc(o)->data, ks_ldc(o)->count);
    ks_ldc(o)->count = 0;
    ks_ldc(o)->sequence++;
}

static void ks_ldc_trigger(KSim *k, KsObj *o, int reason)
{
    int t = ks_ldc(o)->trsync;

    ks_ldc(o)->homing = 0;
    if (t >= 0 && t < k->noid && k->oid[t] && k->oid[t]->kind == KO_TRSYNC) {
        ks_trsync_trigger_now(k, k->oid[t], reason);
    }
}

/* a reading, at the end of the look that read it (now): whether it ends homing */
static void ks_ldc_home_check(KSim *k, KsObj *o, uint32_t value, uint64_t clock)
{
    if (!ks_ldc(o)->homing) {
        return;
    }
    if (value > 0x0fffffff) {
        ks_ldc_trigger(k, o, ks_ldc(o)->error_reason);       /* an error bit, or over range */
        return;
    }
    if (clock < ks_ldc(o)->home_clock) {
        return;                                             /* not yet: homing begins at its clock */
    }
    if (value > ks_ldc(o)->threshold) {
        ks_ldc(o)->trigger_clock = (uint32_t)clock;
        ks_ldc_trigger(k, o, ks_ldc(o)->reason);
    }
}

/* every rest_ticks: a look at the sensor */
static void ks_ldc_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    uint8_t st[2], *d;
    uint64_t ticks = 0;

    ks_timer_set(k, tm, tm->t + ks_ldc(o)->rest_ticks);
    if (!ks_ldc_reg(k, o, KS_LDC_STATUS, st, &ticks) || !(st[1] & KS_LDC_UNREADCONV0)) {
        return;
    }
    d = &ks_ldc(o)->data[ks_ldc(o)->count];
    if (!ks_ldc_reg(k, o, 0x00, d, &ticks) || !ks_ldc_reg(k, o, 0x01, d + 2, &ticks)) {
        return;
    }
    ks_ldc(o)->count += KS_LDC_SAMPLE;
    if (ks_ldc(o)->homing && !o->tm2.at) {
        /* the reading is looked at once its reads are done (a look whose reads outlast the next: that one is not) */
        ks_ldc(o)->read = (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | d[2] << 8 | d[3];
        ks_timer_set(k, &o->tm2, k->now + ticks);
    }
    if (ks_ldc(o)->count + KS_LDC_SAMPLE > KS_LDC_BULK) {
        ks_ldc_send(k, o);
    }
}

static void ks_ldc_looked(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;

    ks_ldc_home_check(k, o, ks_ldc(o)->read, k->now);
}

static void ks_config_ldc1612(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_LDC);

    if (o) {
        o->tm.fn = ks_ldc_event;
        o->tm2.fn = ks_ldc_looked;
        ks_ldc(o)->i2c = a[1];
        ks_ldc(o)->trsync = -1;
    }
}

static void ks_query_ldc1612(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LDC);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    if (!a[1]) {
        return;
    }
    ks_ldc(o)->rest_ticks = a[1];
    ks_ldc(o)->count = 0;
    ks_ldc(o)->sequence = 0;
    ks_timer_set(k, &o->tm, k->now + a[1]);
}

static void ks_query_status_ldc1612(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LDC);
    uint8_t st[2];
    uint64_t ticks = 0;

    if (o && ks_ldc_reg(k, o, KS_LDC_STATUS, st, &ticks)) {
        KS_SEND(k, KR_BULK_STATUS, o->oid, (uint32_t)k->now, (uint32_t)ticks, ks_ldc(o)->sequence,
                ks_ldc(o)->count + (st[1] & KS_LDC_UNREADCONV0 ? KS_LDC_SAMPLE : 0), 0);
    }
}

static void ks_ldc1612_setup_home(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LDC);

    if (!o) {
        return;
    }
    ks_ldc(o)->threshold = (uint32_t)a[2];
    if (!ks_ldc(o)->threshold) {
        ks_ldc(o)->trsync = -1;
        ks_ldc(o)->homing = 0;
        return;
    }
    ks_ldc(o)->home_clock = ks_clock64(k, (uint32_t)a[1]);
    ks_ldc(o)->trigger_clock = (uint32_t)a[1];
    ks_ldc(o)->trsync = a[3];
    ks_ldc(o)->reason = a[4];
    ks_ldc(o)->error_reason = a[5];
    ks_ldc(o)->homing = 1;
}

static void ks_query_ldc1612_home_state(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LDC);

    if (o) {
        KS_SEND(k, KR_LDC_HOME_STATE, o->oid, ks_ldc(o)->homing, ks_ldc(o)->trigger_clock);
    }
}

/* ---- what this family registers ---- */

static KsRsp *const ks_ldc1612_rsps[] = {
    KR_I2C_READ, KR_I2C_RESPONSE, KR_LDC_HOME_STATE,
    NULL
};

static const KsCmd ks_ldc1612_cmds[] = {
    { "config_i2c oid=%c", ks_config_i2c },
    { "i2c_set_bus oid=%c i2c_bus=%u rate=%u address=%u", ks_i2c_set_bus },
    { "i2c_set_sw_bus oid=%c scl_pin=%u sda_pin=%u pulse_ticks=%u address=%u", ks_i2c_set_sw_bus },
    { "i2c_write oid=%c data=%*s", ks_i2c_write },
    { "i2c_read oid=%c reg=%*s read_len=%u", ks_i2c_read },
    { "i2c_transfer oid=%c write=%*s read_len=%u", ks_i2c_transfer },
    { "config_ldc1612 oid=%c i2c_oid=%c", ks_config_ldc1612 },
    { "config_ldc1612_with_intb oid=%c i2c_oid=%c intb_pin=%c", ks_config_ldc1612 },
    { "query_ldc1612 oid=%c rest_ticks=%u", ks_query_ldc1612 },
    { "query_status_ldc1612 oid=%c", ks_query_status_ldc1612 },
    { "ldc1612_setup_home oid=%c clock=%u threshold=%u trsync_oid=%c trigger_reason=%c error_reason=%c", ks_ldc1612_setup_home },
    { "query_ldc1612_home_state oid=%c", ks_query_ldc1612_home_state },
    { NULL }
};

KSIM_REGISTER(ldc1612, ks_ldc1612_cmds, ks_ldc1612_rsps, NULL, .state_size = sizeof(KsI2cBuses), .dict = ks_i2c_leaf);
