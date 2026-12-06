/*
 * The K3's tool head chip (klipper_sim_k3noz.c.inc) and the K3's form of transparent_send
 * (klipper_sim_transparent.c.inc) in the engine's stand-alone test: a made-up LSM6DSOE on the SPI
 * oid's select pin, a made-up board on the second serial port.  Included by klipper_sim_test.c.inc
 * (after klipper_sim_transparent_test.c.inc).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/* the sensor: a queue of tagged words; what was written to 0x09 and 0x0A; whether a look finds words were lost */
static struct {
    struct {
        uint8_t tag;
        int16_t v[3];
    } q[600];
    int head, n, takes, asks;
    int ctrl3, ctrl4;                   /* 0x09, 0x0A (-1: never written) */
    bool lost;
    uint8_t wrote[32][2];
    int nwrote;
} TN;

static void tn_put(int tag, int16_t x, int16_t y, int16_t z)
{
    int i = (TN.head + TN.n++) % 600;

    TN.q[i].tag = tag << 3;
    TN.q[i].v[0] = x;
    TN.q[i].v[1] = y;
    TN.q[i].v[2] = z;
}

static bool tn_spi(void *o, int cs, const uint8_t *out, uint8_t *in, int len)
{
    if (cs != 4) {
        return false;
    }
    memset(in, 0, len);
    if (out[0] == 0xba && len == 3) {
        TN.asks++;
        in[1] = TN.n & 0xff;
        in[2] = (TN.n >> 8 & 3) | (TN.lost ? 0x40 : 0);
        TN.lost = false;
    } else if (out[0] == 0xf8 && len == 8) {
        if (TN.n) {
            int i;

            in[1] = TN.q[TN.head].tag;
            for (i = 0; i < 3; i++) {
                in[2 + 2 * i] = TN.q[TN.head].v[i];
                in[3 + 2 * i] = (uint16_t)TN.q[TN.head].v[i] >> 8;
            }
            TN.head = (TN.head + 1) % 600;
            TN.n--;
            TN.takes++;
        }
    } else if (len == 2 && !(out[0] & 0x80)) {
        if (TN.nwrote < 32) {
            TN.wrote[TN.nwrote][0] = out[0];
            TN.wrote[TN.nwrote++][1] = out[1];
        }
        if (out[0] == 0x09) {
            TN.ctrl3 = out[1];
        } else if (out[0] == 0x0a) {
            TN.ctrl4 = out[1];
            if (!out[1]) {
                TN.n = 0;               /* bypass: the queue empties */
            }
        }
    }
    return true;
}

static void tn_new(void)
{
    static const uint8_t blob[100] = { 1, 2, 3 };
    KsHw hw = { NULL, t_send, t_wake_at, t_pin_out, t_pin_input, t_pin_in, t_adc, t_tmc, tn_spi, t_gauge, t_leds, t_restart, t_say };
    char *d = t_dictionary(false);

    ksim_free(T.k);
    memset(&T, 0, sizeof(T));
    memset(T.pin, -1, sizeof(T.pin));
    memset(&TN, 0, sizeof(TN));
    TN.ctrl3 = TN.ctrl4 = -1;
    T.k = ksim_new(&hw, "nozzle", d, strlen(d), blob, sizeof(blob), 16);
    CHECK(T.k != NULL);
    ksim_restart(T.k, 0);
    free(d);
}

/* the board moves the swap pin (PA15) at `now` */
static void tn_swap(uint64_t now, int level)
{
    t_run(now);
    T.input[15] = level;
    ksim_pin_seen(T.k, 15, now);
}

/* one axis of a lsm6dsoe_data as Creality's lsm6dsoe.py reads it (unpack_axis_block): the five values / 4; the bytes it took */
static int tn_unpack(const uint8_t *d, int axis, int at, int v[5])
{
    static const int shift_of[7] = { 0, 0, 1, 2, 3, 4, 5 };
    int raw = d[2 * axis] | d[2 * axis + 1] << 8, meta = raw >> 14 & 3, base, i, dd[4];
    const uint8_t *p = d + 6 + at;

    if (meta < 2) {
        base = raw & 0x3fff;
        base -= base & 0x2000 ? 0x4000 : 0;
    } else if (meta == 2) {
        base = raw & 0x1fff;
        base = (base - (base & 0x1000 ? 0x2000 : 0)) * 2;
    } else {
        meta += raw >> 12 & 3;
        base = raw & 0xfff;
        base = (base - (base & 0x800 ? 0x1000 : 0)) * 4;
    }
    if (meta == 0) {
        for (i = 0; i < 4; i++) {
            dd[i] = (int8_t)p[i];
        }
        at += 4;
    } else {
        dd[0] = p[0] << 2 | p[1] >> 6;
        dd[1] = (p[1] & 0x3f) << 4 | p[2] >> 4;
        dd[2] = (p[2] & 0xf) << 6 | p[3] >> 2;
        dd[3] = (p[3] & 3) << 8 | p[4];
        for (i = 0; i < 4; i++) {
            dd[i] -= dd[i] & 0x200 ? 0x400 : 0;
        }
        at += 5;
    }
    v[0] = base;
    for (i = 0; i < 4; i++) {
        v[i + 1] = base + dd[i] * (1 << shift_of[meta]);
    }
    return at;
}

#define TN_CONFIG   "config_lsm6dsoe oid=%c spi_oid=%c"
#define TN_QUERY    "query_lsm6dsoe oid=%c clock=%u rest_ticks=%u"
#define TN_START    "start_imu_home_gpio oid=%c lsm6dsoe_oid=%c swap_pin=%u pull_up=%c"
#define TN_BLOCK    "query_lsm6dsoe_home_stream_block oid=%c idx=%hu count=%c axis=%c"
#define TN_SEND     "transparent_send oid=%c seq=%u write=%*s timeout_ms=%u"

static void tn_configure(void)
{
    t_configure(4);
    CMD(110, "config_spi", L(0), L(4), L(0));
    CMD(111, TN_CONFIG, L(1), L(0));
    CMD(120, "finalize_config", L(1));
}

static void test_k3noz_stream(void)
{
    static const int16_t ax[5] = { 0, 4000, -4000, 8000, 2000 }, gx[5] = { 100, 104, 96, 120, 80 };
    int i, v[5], at;
    TMsg *m;

    tn_new();
    tn_configure();
    /* five of each, then a sixth accelerometer word */
    for (i = 0; i < 5; i++) {
        tn_put(2, ax[i], -ax[i], 1000 + 4 * i);
        tn_put(1, gx[i], 0, -8);
    }
    tn_put(2, 7, 7, 7);
    CMD(10000, TN_QUERY, L(1), L(20000), L(1000));
    t_run(19999);
    CHECK(TN.ctrl4 == -1 && TN.takes == 0);
    t_run(20001);
    CHECK(TN.ctrl4 == 6 && TN.takes == 0);
    /* a rest later the words are read one after another (eleven bytes each), the tenth makes a lsm6dsoe_data */
    t_run(21000);
    CHECK(TN.takes == 0);
    t_run(21011 + 10 * 57);
    CHECK(TN.takes == 10 && t_count(KR_LSM_DATA) == 1);
    m = t_last(KR_LSM_DATA);
    CHECK(m->v[1] == 0);
    at = tn_unpack(m->data, 0, 0, v);
    for (i = 0; i < 5; i++) {
        CHECK(abs(v[i] - (ax[i] >> 2)) <= 4);  /* (the differences lose their low bits, shifted by 2) */
    }
    at = tn_unpack(m->data, 1, at, v);
    CHECK(abs(v[3] - (-8000 >> 2)) <= 4);
    at = tn_unpack(m->data, 2, at, v);
    CHECK(v[0] == 250 && v[4] == 254);
    CHECK(at == 14 && m->dlen == 38);
    at = tn_unpack(m->data + 6 + (m->dlen - 12 - 12), 0, 0, v);
    CHECK(v[0] == 25 && v[3] == 30 && v[4] == 20);
    /* after a lsm6dsoe_data, one word waiting is left for the next rest (more than nine: read at once) */
    CHECK(TN.n == 1);
    t_run(22000);
    CHECK(TN.n == 1);
    t_run(22700);
    CHECK(TN.n == 0);
    /* the end: the queue off; one word read made "buffered" 4, so four bytes of the last packet go out first */
    TN.lost = true;
    tn_put(1, 1, 1, 1);
    CMD(23000, TN_QUERY, L(1), L(0), L(0));
    CHECK(TN.ctrl4 == 0 && t_count(KR_LSM_DATA) == 2);
    m = t_last(KR_LSM_DATA);
    CHECK(m->v[1] == 1 && m->dlen == 8);
    m = t_last(KR_LSM_STATUS);
    CHECK(m && m->v[1] == 23000 && m->v[3] == 2 && m->v[4] == 0 && m->v[6] == 1);
    t_run(40000);
    CHECK(t_count(KR_LSM_DATA) == 2);
    CMD(40001, "query_lsm6dsoe_status", L(1));
    m = t_last(KR_LSM_STATUS);
    CHECK(m->v[1] == 40001 && m->v[2] == 15 && m->v[5] == 0);
}

static void test_k3noz_home(void)
{
    uint8_t regs[4] = { 0x10, 0x66, 0x11, 0x6c };
    TMsg *m;
    int i;

    tn_new();
    tn_configure();
    T.input[15] = 1;
    CMD(1000, TN_START, L(2), L(1), L(15), L(1));
    m = t_last(KR_IMU_GPIO);
    CHECK(m && m->v[0] == 2 && m->v[1] == 1);
    /* hold, as Klipper asks before a homing */
    CMD(1100, "set_lsm6dsoe_home_fifo_hold", L(1), L(1));
    CHECK(t_last(KR_LSM_HOLD)->v[1] == 1);
    /* START: the PA15 low; the report at once; the sensor's queue is left alone while held */
    for (i = 0; i < 300; i++) {
        tn_put(2, i, 1000 + i, -i);
        tn_put(1, 5, 5, 5);
    }
    tn_swap(5000, 0);
    m = t_last(KR_LSM_EVENT);
    CHECK(m && m->v[0] == 1 && m->v[1] == 1 && m->v[2] == 1 && m->v[3] == 5000 && m->v[4] == 0 && m->v[5] == 2);
    t_run(200000);
    CHECK(TN.takes == 0 && t_count(KR_LSM_DATA) == 0);
    /* END: the queue stopped (0x09 = 0), drained into the ring, which keeps the last 256; the report, the pin high */
    tn_swap(300000, 1);
    CHECK(TN.ctrl3 == 0 && t_count(KR_LSM_EVENT) == 1);
    t_run(400000);
    m = t_last(KR_LSM_EVENT);
    CHECK(t_count(KR_LSM_EVENT) == 2 && m->v[2] == 2 && m->v[4] == 255 && m->v[5] == 0 && TN.n == 0 && T.pin[15] == 1);
    CHECK(m->v[3] > 340000 && m->v[3] < 370000);
    CMD(400001, "query_lsm6dsoe_home_stream_count", L(1));
    CHECK(t_last(KR_LSM_COUNT)->v[1] == 256);
    CMD(400002, TN_BLOCK, L(1), L(250), L(10), L(1));
    m = t_last(KR_LSM_BLOCK);
    CHECK(m->v[1] == 250 && m->v[2] == 6 && m->v[3] == 0 && m->v[4] == 1000 + 44 + 250 && m->v[9] == 1000 + 299 && m->v[10] == 0);
    CMD(400003, TN_BLOCK, L(1), L(256), L(10), L(0));
    CHECK(t_last(KR_LSM_BLOCK)->v[3] == 1 && t_last(KR_LSM_BLOCK)->v[2] == 0);
    CMD(400004, TN_BLOCK, L(1), L(0), L(10), L(3));
    CHECK(t_last(KR_LSM_BLOCK)->v[3] == 1);
    CMD(400005, "query_lsm6dsoe_home_stream_sample", L(1), L(0));
    m = t_last(KR_LSM_SAMPLE);
    CHECK(m->v[1] == 0 && m->v[3] == 44 && m->v[4] == 1044 && m->v[5] == -44);
    CMD(400006, "query_lsm6dsoe_home_fifo_stats", L(1));
    m = t_last(KR_LSM_STATS);
    CHECK(m->v[1] == 1 && m->v[2] == 300 && m->v[3] == 256);
    /* the registers put back: each pair written, the pairs counted */
    TN.nwrote = 0;
    t_cmd_data(400007, "restore_imu_home_regs", regs, 4, 1, 2, L(1), L(4));
    CHECK(t_last(KR_LSM_RESTORE)->v[1] == 2 && TN.nwrote == 2 && TN.wrote[1][0] == 0x11 && TN.wrote[1][1] == 0x6c);
    /* a second homing: a new session, its ring from 0 */
    T.pin[15] = -1;
    tn_put(2, 1, 2, 3);
    tn_swap(500000, 0);
    CHECK(t_last(KR_LSM_EVENT)->v[1] == 2 && t_last(KR_LSM_EVENT)->v[2] == 1);
    tn_swap(600000, 1);
    t_run(700000);
    CHECK(t_last(KR_LSM_EVENT)->v[2] == 2 && t_last(KR_LSM_EVENT)->v[4] == 0);
    CMD(700001, "query_lsm6dsoe_home_stream_count", L(1));
    CHECK(t_last(KR_LSM_COUNT)->v[1] == 1);
    /* stopped: no more edges seen */
    CMD(700002, "stop_imu_home_gpio", L(2));
    CHECK(t_last(KR_IMU_GPIO)->v[1] == 0);
    tn_swap(800000, 0);
    CHECK(t_count(KR_LSM_EVENT) == 4);
    CMD(800001, "stop_imu_home_gpio", L(3));
    CHECK(t_last(KR_IMU_GPIO)->v[0] == 3 && !T.k->shutdown);
    /* restarted with another oid, a stop with the wrong one: the chip stops */
    CMD(800002, TN_START, L(2), L(1), L(15), L(1));
    CMD(800003, "stop_imu_home_gpio", L(3));
    CHECK(T.k->shutdown);

    /* odd data for the registers; a swap pin out of PA10-PA15 */
    tn_new();
    tn_configure();
    t_cmd_data(1000, "restore_imu_home_regs", regs, 3, 1, 2, L(1), L(3));
    CHECK(T.k->shutdown && t_count(KR_LSM_RESTORE) == 0);
    tn_new();
    tn_configure();
    CMD(1000, TN_START, L(2), L(1), L(9), L(1));
    CHECK(T.k->shutdown && t_count(KR_IMU_GPIO) == 0);
}

/* the K3's tool head's port: a frame to 0x81 answered with a frame of three bytes and a good check; to 0x82 with a bad check,
 * after two bytes of noise; to 0x83 with a length of 2; else nothing */
static int tn_behind(void *o, const uint8_t *out, int outlen, uint8_t *in, int inmax)
{
    uint8_t f[6] = { 0xf7, out[1], 3, 0x12, 0x34, 0 };

    f[5] = ks_tp_crc8(f + 2, 3);
    if (outlen < 2 || out[1] < 0x81 || out[1] > 0x83) {
        return 0;
    }
    if (out[1] == 0x82) {
        in[0] = 0x00;
        in[1] = 0x55;
        f[5] ^= 1;
        memcpy(in + 2, f, 6);
        return 8;
    }
    if (out[1] == 0x83) {
        f[2] = 2;
    }
    memcpy(in, f, 6);
    return 6;
}

static void test_transparent_seq(void)
{
    static const uint8_t ask[4] = { 0xf7, 0x81, 0x01, 0x00 }, bad[4] = { 0xf7, 0x82, 0x01, 0x00 }, two[4] = { 0xf7, 0x83, 0x01, 0x00 };
    static const uint8_t none[4] = { 0xf7, 0x99, 0x01, 0x00 };
    TMsg *m;

    tn_new();
    T.k->hw.behind = tn_behind;
    t_configure(4);
    CMD(110, "config_transparent", L(1));
    CMD(120, "finalize_config", L(1));
    /* out 0.2 ms later (4 bytes), the turn, the frame's 6 bytes: status 0, the frame */
    t_cmd_data(1000, TN_SEND, ask, 4, 2, 4, L(1), L(7), L(4), L(50));
    t_run(1000 + 200 + 174 + 200 + 260 - 2);
    CHECK(t_count(KR_TRANSPARENT_SEQ) == 0);
    /* (one sent meanwhile: busy, status 2 at once) */
    t_cmd_data(1100, TN_SEND, ask, 4, 2, 4, L(1), L(8), L(4), L(50));
    m = t_last(KR_TRANSPARENT_SEQ);
    CHECK(m && m->v[1] == 8 && m->v[2] == 2 && m->dlen == 0);
    t_run(1000 + 200 + 174 + 200 + 260 + 2);
    m = t_last(KR_TRANSPARENT_SEQ);
    CHECK(t_count(KR_TRANSPARENT_SEQ) == 2 && m->v[0] == 1 && m->v[1] == 7 && m->v[2] == 0 && m->dlen == 6 && m->data[4] == 0x34);
    /* the same seq again: the same answer, at once, nothing sent */
    t_cmd_data(5000, TN_SEND, bad, 4, 2, 4, L(1), L(7), L(4), L(50));
    m = t_last(KR_TRANSPARENT_SEQ);
    CHECK(t_count(KR_TRANSPARENT_SEQ) == 3 && m->v[1] == 7 && m->v[2] == 0 && m->dlen == 6);
    /* a bad check (after noise): status 4, nothing */
    t_cmd_data(6000, TN_SEND, bad, 4, 2, 4, L(1), L(9), L(4), L(50));
    t_run(9000);
    m = t_last(KR_TRANSPARENT_SEQ);
    CHECK(m->v[1] == 9 && m->v[2] == 4 && m->dlen == 0);
    /* a length of 2: status 4 */
    t_cmd_data(10000, TN_SEND, two, 4, 2, 4, L(1), L(10), L(4), L(50));
    t_run(13000);
    m = t_last(KR_TRANSPARENT_SEQ);
    CHECK(m->v[1] == 10 && m->v[2] == 4 && m->dlen == 0);
    /* nobody: status 1 when the time is up */
    t_cmd_data(20000, TN_SEND, none, 4, 2, 4, L(1), L(11), L(4), L(50));
    t_run(20000 + 374 + 50000 - 2);
    CHECK(t_last(KR_TRANSPARENT_SEQ)->v[1] == 10);
    t_run(20000 + 374 + 50000 + 2);
    m = t_last(KR_TRANSPARENT_SEQ);
    CHECK(m->v[1] == 11 && m->v[2] == 1 && m->dlen == 0);
    /* nothing to send: status 3 */
    t_cmd_data(100000, TN_SEND, ask, 0, 2, 4, L(1), L(12), L(0), L(50));
    m = t_last(KR_TRANSPARENT_SEQ);
    CHECK(m->v[1] == 12 && m->v[2] == 3 && !T.k->shutdown);
}

static void test_k3noz(void)
{
    test_k3noz_stream();
    test_k3noz_home();
    test_transparent_seq();
}
