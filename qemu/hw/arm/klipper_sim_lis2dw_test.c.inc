/*
 * The LIS2DW12 as Klipper's first firmware reads it (klipper_sim_lis2dw.c.inc) in the engine's
 * stand-alone test, with a made-up chip on the SPI oid's select pin.  Included by
 * klipper_sim_test.c.inc.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

static struct {
    int fill, takes, asks;              /* measurements waiting; measurements taken; times the number was asked */
    bool lost;
    int ctrl;                           /* what was last written to 0x2E (-1: nothing yet) */
} TL;

/* the chip: a measurement's six bytes are its number; the number waiting with the "lost" bit, which a look clears */
static bool tl_spi(void *o, int cs, const uint8_t *out, uint8_t *in, int len)
{
    if (cs != 4) {
        return false;
    }
    memset(in, 0, len);
    if (out[0] == (0x28 | 0x80) && len == 7) {
        TL.takes++;
        memset(in + 1, TL.takes, 6);
        TL.fill -= TL.fill > 0;
    } else if (out[0] == (0x2f | 0x80) && len == 2) {
        TL.asks++;
        in[1] = TL.fill | (TL.lost ? 0x40 : 0);
        TL.lost = false;
    } else if (out[0] == 0x2e && len == 2) {
        TL.ctrl = out[1];
    }
    return true;
}

static void tl_new(void)
{
    static const uint8_t blob[100] = { 1, 2, 3 };
    KsHw hw = { NULL, t_send, t_wake_at, t_pin_out, t_pin_input, t_pin_in, t_adc, t_tmc, tl_spi, t_gauge, t_leds, t_restart, t_say };
    char *d = t_dictionary(false);

    ksim_free(T.k);
    memset(&T, 0, sizeof(T));
    memset(T.pin, -1, sizeof(T.pin));
    memset(&TL, 0, sizeof(TL));
    TL.ctrl = -1;
    T.k = ksim_new(&hw, "mcu", d, strlen(d), blob, sizeof(blob), 16);
    CHECK(T.k != NULL);
    ksim_restart(T.k, 0);
    free(d);
}

#define TL_CONFIG   "config_lis2dw oid=%c spi_oid=%c"
#define TL_QUERY    "query_lis2dw oid=%c clock=%u rest_ticks=%u"

static void test_lis2dw(void)
{
    TMsg *m;

    tl_new();
    t_configure(4);
    CMD(110, "config_spi", L(0), L(4), L(0));
    CMD(111, TL_CONFIG, L(1), L(0));
    CMD(120, "finalize_config", L(1));
    /* a start: nothing until its clock; then the queue on, and the first look a rest later (two bytes: 10 us) */
    TL.fill = 3;
    CMD(10000, TL_QUERY, L(1), L(20000), L(2500));
    t_run(19999);
    CHECK(TL.ctrl == -1 && TL.takes == 0);
    t_run(20001);
    CHECK(TL.ctrl == 0xc0 && TL.takes == 0);
    t_run(22509);
    CHECK(TL.takes == 0);
    /* three wait: one taken, and while some still wait a rest after it (and the 47 us its nine bytes took) */
    t_run(22511);
    CHECK(TL.takes == 1);
    t_run(25056);
    CHECK(TL.takes == 1);
    t_run(25058);
    CHECK(TL.takes == 2);
    t_run(27605);
    CHECK(TL.takes == 3 && TL.asks == 3);
    /* none waits any more: taken again at once, from the empty queue, until one waits */
    t_run(27652);
    CHECK(TL.takes == 4);
    t_run(27699);
    CHECK(TL.takes == 5);
    TL.fill = 5;
    t_run(27746);
    CHECK(TL.takes == 6 && TL.fill == 4 && t_count(KR_LIS2DW_DATA) == 0);
    /* asked how it stands (the command the Creator 5's family has too): six measurements held, four waiting */
    CMD(27800, "query_lis2dw_status", L(1));
    m = t_last(KR_LIS2DW_STATUS);
    CHECK(m && m->v[0] == 1 && m->v[1] == 27800 && m->v[2] == 10 && m->v[3] == 0 && m->v[4] == 36 && m->v[5] == 4 && m->v[6] == 0);
    t_run(30291);
    CHECK(TL.takes == 6);
    /* some were lost: counted once; the eighth measurement fills a message */
    TL.lost = true;
    t_run(32840);
    CHECK(TL.takes == 8 && t_count(KR_LIS2DW_DATA) == 1);
    m = t_last(KR_LIS2DW_DATA);
    CHECK(m->v[0] == 1 && m->v[1] == 0 && m->dlen == 48 && m->data[0] == 1 && m->data[5] == 1 && m->data[42] == 8 && m->data[47] == 8);
    /* a full queue reads as none waiting in the status (five bits of the number) */
    TL.fill = 32;
    CMD(32900, "query_lis2dw_status", L(1));
    m = t_last(KR_LIS2DW_STATUS);
    CHECK(m->v[3] == 1 && m->v[4] == 0 && m->v[5] == 0 && m->v[6] == 1);
    TL.fill = 2;
    /* the end: one more taken, the queue off, what is held sent, a status after it; then nothing more */
    CMD(33000, TL_QUERY, L(1), L(0), L(0));
    CHECK(TL.takes == 9 && TL.ctrl == 0 && t_count(KR_LIS2DW_DATA) == 2);
    m = t_last(KR_LIS2DW_DATA);
    CHECK(m->v[1] == 1 && m->dlen == 6 && m->data[0] == 9 && m->data[5] == 9);
    m = t_last(KR_LIS2DW_STATUS);
    CHECK(m->v[1] == 33047 && m->v[3] == 2 && m->v[4] == 0 && m->v[5] == 1 && m->v[6] == 1);
    t_run(100000);
    CHECK(TL.takes == 9 && !T.k->shutdown);
    /* a new start counts from 0 again; a shutdown ends the taking */
    CMD(100001, TL_QUERY, L(1), L(101000), L(2500));
    t_run(103511);
    CHECK(TL.takes == 10);
    CMD(103520, "query_lis2dw_status", L(1));
    m = t_last(KR_LIS2DW_STATUS);
    CHECK(m->v[3] == 0 && m->v[4] == 6 && m->v[6] == 0);
    CMD(103530, "emergency_stop");
    t_run(200000);
    CHECK(TL.takes == 10 && T.k->shutdown);

    /* an SPI oid that is none: taken, and nothing answers - the line reads high: 63 waiting, a loss at every look */
    tl_new();
    t_configure(4);
    CMD(111, TL_CONFIG, L(1), L(0));
    CMD(120, "finalize_config", L(1));
    CMD(1000, TL_QUERY, L(1), L(2000), L(2500));
    t_run(8000);
    CMD(8001, TL_QUERY, L(1), L(0), L(0));
    m = t_last(KR_LIS2DW_DATA);
    CHECK(!T.k->shutdown && TL.takes == 0 && t_count(KR_LIS2DW_DATA) == 1 && m->dlen == 18 && m->data[0] == 0xff);
    CHECK(t_last(KR_LIS2DW_STATUS)->v[6] == 3);
}

/* the later form (the Snapmaker U1's heads): the same command to configure, sensor_bulk_data and sensor_bulk_status */
static void test_lis2dw_bulk(void)
{
    TMsg *m;

    tl_new();
    ks_rsp_slot(T.k, KR_LIS2DW_STATUS)->have = false;      /* (that firmware's dictionary has no lis2dw_status) */
    t_configure(4);
    CMD(110, "config_spi", L(0), L(4), L(0));
    CMD(111, TL_CONFIG, L(1), L(0));
    CMD(120, "finalize_config", L(1));
    /* a start: the first measurement a rest later; while some wait the next at the task's next turn (nine bytes: 18 us, and 10) */
    TL.fill = 3;
    CMD(10000, "query_lis2dw oid=%c rest_ticks=%u", L(1), L(2500));
    t_run(12499);
    CHECK(TL.takes == 0);
    t_run(12500);
    CHECK(TL.takes == 1 && TL.fill == 2);
    t_run(12527);
    CHECK(TL.takes == 1);
    t_run(12528);
    CHECK(TL.takes == 2);
    t_run(12556);
    CHECK(TL.takes == 3 && TL.fill == 0 && TL.asks == 3);
    /* none waits: a rest (from the end of the nine bytes) */
    t_run(15073);
    CHECK(TL.takes == 3);
    t_run(15074);
    CHECK(TL.takes == 4);
    /* how it stands: 24 bytes held and two measurements waiting; the two bytes took 4 us */
    TL.fill = 2;
    CMD(15100, "query_lis2dw_status", L(1));
    m = t_last(KR_BULK_STATUS);
    CHECK(m && m->v[0] == 1 && m->v[1] == 15100 && m->v[2] == 4 && m->v[3] == 0 && m->v[4] == 24 + 12 && m->v[5] == 0 && t_count(KR_LIS2DW_STATUS) == 0);
    /* some were lost: counted; the eighth measurement fills a message */
    TL.fill = 6;
    TL.lost = true;
    t_run(20000);
    CHECK(TL.takes == 10 && t_count(KR_BULK_DATA) == 1 && t_count(KR_LIS2DW_DATA) == 0);
    m = t_last(KR_BULK_DATA);
    CHECK(m->v[0] == 1 && m->v[1] == 0 && m->dlen == 48 && m->data[0] == 1 && m->data[47] == 8);
    CMD(20001, "query_lis2dw_status", L(1));
    m = t_last(KR_BULK_STATUS);
    CHECK(m->v[3] == 1 && m->v[4] == 12 && m->v[5] == 1);
    /* the end: nothing more is taken, nothing sent; a new start counts from 0 */
    CMD(20100, "query_lis2dw oid=%c rest_ticks=%u", L(1), L(0));
    t_run(40000);
    CHECK(TL.takes == 10 && t_count(KR_BULK_DATA) == 1 && !T.k->shutdown);
    CMD(40001, "query_lis2dw oid=%c rest_ticks=%u", L(1), L(2500));
    CMD(40002, "query_lis2dw_status", L(1));
    m = t_last(KR_BULK_STATUS);
    CHECK(m->v[3] == 0 && m->v[4] == 0 && m->v[5] == 0);
    t_run(42501);
    CHECK(TL.takes == 11);
}
