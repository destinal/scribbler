/*
 * Snapmaker's commands (klipper_sim_snapmaker.c.inc) in the engine's stand-alone test: the
 * made-up dictionary's chip (1 MHz) with a made-up coil on PA0.
 * Included by klipper_sim_test.c.inc.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

static double ts_hz;                    /* what the coil swings at */

static double ts_count_hz(void *o, int pin)
{
    return pin == 0 ? ts_hz : 0;
}

static void ts_new(void)
{
    static const uint8_t blob[100] = { 1, 2, 3 };
    KsHw hw = { NULL, t_send, t_wake_at, t_pin_out, t_pin_input, t_pin_in, t_adc, t_tmc, t_spi, t_gauge, t_leds, t_restart, t_say, ts_count_hz };
    char *d = t_dictionary(false), *more;
    int added;

    ksim_free(T.k);
    memset(&T, 0, sizeof(T));
    memset(T.pin, -1, sizeof(T.pin));
    more = ks_dict_augment(d, strlen(d), "e0", &added);
    T.k = ksim_new(&hw, "e0", more ? more : d, strlen(more ? more : d), blob, sizeof(blob), 16);
    CHECK(T.k != NULL);
    ksim_restart(T.k, 0);
    free(d);
    free(more);
}

#define TS_ENDSTOP  "config_endstop oid=%c pin=%c pull_up=%c is_pulse_gpio=%c"
#define TS_STEPPER  "config_stepper oid=%c step_pin=%c dir_pin=%c invert_step=%c step_pulse_ticks=%u type=%u index=%u"
#define TS_STEP     "queue_step oid=%c interval=%u count=%hu add=%hi line=%u"

static TMsg *ts_info(uint64_t now)
{
    CMD(now, "query_inductance_coil_config_info", L(1));
    return t_last(KR_SM_COIL_INFO);
}

static int ts_switch(uint64_t now)
{
    CMD(now, "endstop_query_state", L(0));
    return (int)t_last(KR_ENDSTOP_STATE)->v[3];
}

static void test_snapmaker(void)
{
    TMsg *m;
    int n;

    /* the U1's numbers: the time of 200 swings, five of them summed.  10 kHz: 100000 ticks of the 1 MHz chip */
    ts_hz = 10000;
    ts_new();
    t_configure(6);
    CMD(110, "inductance_coil_config", L(1), L(1), L(200), L(1000), L(2000000), L(0), L(0), L(12000), L(12000), L(5));
    CMD(111, TS_ENDSTOP, L(0), L(0), L(0), L(1));
    CMD(112, "config_trsync", L(2));
    CMD(113, TS_STEPPER, L(3), L(20), L(21), L(0), L(0), L(3), L(0));
    CMD(114, "config_power_loss_check", L(4), L(0), L(2000), L(0), L(540000), L(20), L(2));
    CMD(115, "config_sc7a20", L(5), L(9));
    CMD(120, "finalize_config", L(1));
    CHECK(!T.k->shutdown);
    /* below the threshold: not triggered; the switch that is the coil's level says the same */
    m = ts_info(200);
    CHECK(m && m->v[1] == 1 && m->v[2] == 200 && m->v[7] == 12000 && m->v[9] == 10000 && m->v[10] == 0);
    CHECK(ts_switch(201) == 0);
    ts_hz = 12500;
    CHECK(ts_info(210)->v[10] == 1 && ts_switch(211) == 1);
    /* thresholds 30 Hz either side of the frequency now, both ways: within them nothing, outside triggered */
    ts_hz = 10000;
    CMD(300, "virtual_gpio_trigger", L(1), L(0), L(1), L(0), L(30), L(-30), L(1));
    m = ts_info(301);
    CHECK(m->v[5] == 1 && m->v[7] == 10030 && m->v[8] == 9970 && m->v[10] == 0);
    ts_hz = 10040;
    CHECK(ts_switch(302) == 1);
    ts_hz = 9960;
    CHECK(ts_switch(303) == 1);
    ts_hz = 10010;
    CHECK(ts_switch(304) == 0);
    /* not forced: set, not used */
    CMD(310, "virtual_gpio_trigger", L(1), L(1), L(0), L(0), L(5000), L(5000), L(0));
    CHECK(ts_info(311)->v[7] == 10030 && ts_switch(312) == 0);
    /* turned round; no swings at all: triggered whatever is asked */
    CMD(320, "virtual_gpio_trigger", L(1), L(1), L(0), L(1), L(12000), L(12000), L(1));
    CHECK(ts_switch(321) == 1);
    ts_hz = 0;
    CHECK(ts_switch(322) == 1 && ts_info(323)->v[9] == 0);
    /* at a clock: the old thresholds until then */
    ts_hz = 10000;
    CMD(400, "virtual_gpio_trigger_with_timer", L(1), L(1), L(0), L(0), L(9000), L(9000), L(1), L(5000));
    CHECK(ts_switch(401) == 1 && ts_info(402)->v[7] == 12000);
    CHECK(ts_switch(5001) == 1 && ts_info(5002)->v[7] == 9000 && ts_info(5002)->v[6] == 0);
    /* the stream: a frequency every 1000 ticks, thirteen to a message */
    n = t_count(KR_BULK_DATA);
    CMD(6000, "query_inductance_coil", L(1), L(1000));
    t_run(6000 + 13 * 1000 + 1);
    m = t_last(KR_BULK_DATA);
    CHECK(t_count(KR_BULK_DATA) == n + 1 && m->v[0] == 1 && m->v[1] == 0 && m->dlen == 52 && m->data[0] == (10000 & 0xff) && m->data[1] == 10000 >> 8
          && m->data[2] == 0);
    CMD(20000, "query_inductance_coil_status", L(1));
    CHECK(t_last(KR_BULK_STATUS)->v[3] == 1);
    CMD(20001, "query_inductance_coil", L(1), L(0));
    n = t_count(KR_BULK_DATA);
    t_run(60000);
    CHECK(t_count(KR_BULK_DATA) == n);
    /* homing on the level: steps until the coil is faster than the threshold */
    CMD(60050, "virtual_gpio_trigger", L(1), L(1), L(0), L(0), L(12000), L(12000), L(1));
    T.edges[20] = 0;
    CMD(60100, "reset_step_clock", L(3), L(61000));
    CMD(60101, TS_STEP, L(3), L(100), L(1000), L(0), L(7));
    CMD(60102, "trsync_start", L(2), L(61000), L(0), L(4));
    CMD(60103, "stepper_stop_on_trigger", L(3), L(2));
    CMD(60104, "endstop_home", L(0), L(61000), L(10), L(2), L(50), L(1), L(2), L(1));
    t_run(70000);
    CHECK(T.edges[20] > 50);
    n = T.edges[20];
    ts_hz = 13000;
    t_run(71000);
    CHECK(T.edges[20] - n < 20 && T.k->moves == 0);
    n = T.edges[20];
    t_run(80000);
    CHECK(T.edges[20] == n);
    /* power loss: nothing saved; the line high twice running while a print is marked - the flag and the save pins */
    CMD(80010, "query_power_loss_flash_valid", L(4));
    CHECK(t_last(KR_SM_PL_FLASH) && t_last(KR_SM_PL_FLASH)->v[2] == 0);
    CMD(80011, "query_power_loss_stepper_info", L(4), L(255), L(0));
    CHECK(t_last(KR_SM_PL_STEPPER_RESULT) && t_last(KR_SM_PL_STEPPER_RESULT)->v[1] == 1);
    T.input[24] = 1;
    t_run(90000);
    CMD(90001, "query_power_loss_status", L(4));
    CHECK(t_last(KR_SM_PL_STATUS)->v[4] == 0 && t_last(KR_SM_PL_STATUS)->v[5] == 1 && t_last(KR_SM_PL_STATUS)->v[3] == 0xff);
    T.input[24] = 0;
    CMD(90002, "enable_power_loss", L(4), L(1), L(77), L(0));
    t_run(100000);
    CMD(100001, "query_power_loss_status", L(4));
    CHECK(t_last(KR_SM_PL_STATUS)->v[4] == 0);
    T.input[24] = 1;
    t_run(101000);
    CMD(101001, "query_power_loss_status", L(4));
    CHECK(t_last(KR_SM_PL_STATUS)->v[4] == 0);
    t_run(105000);
    CMD(105001, "query_power_loss_status", L(4));
    CHECK(t_last(KR_SM_PL_STATUS)->v[4] == 1 && T.pin[19] == 0 && T.pin[16] == 1 && T.pin[23] == 1);
    n = t_count(KR_SM_PL_REPORT);
    CMD(105002, "update_report_interval", L(4), L(1000));
    t_run(108500);
    CHECK(t_count(KR_SM_PL_REPORT) == n + 3 && t_last(KR_SM_PL_REPORT)->v[4] == 1);
    CHECK(!T.k->shutdown);
    /* one coil only; a window of none */
    CMD(109000, "inductance_coil_config", L(5), L(1), L(200), L(1000), L(2000000), L(0), L(0), L(12000), L(12000), L(5));
    CHECK(T.k->shutdown);
    ts_new();
    t_configure(2);
    CMD(110, "inductance_coil_config", L(1), L(1), L(200), L(1000), L(2000000), L(0), L(0), L(12000), L(12000), L(0));
    CHECK(T.k->shutdown);
    /* counting in a fixed time: 10 kHz for 1000 us, five summed - 50; triggered from 12 kHz (60) */
    ts_new();
    t_configure(2);
    ts_hz = 10000;
    CMD(110, "inductance_coil_config", L(1), L(0), L(200), L(1000), L(2000000), L(0), L(0), L(12000), L(12000), L(5));
    CMD(120, "finalize_config", L(1));
    CHECK(ts_info(200)->v[9] == 10000 && ts_info(201)->v[10] == 0);
    ts_hz = 12000;
    CHECK(ts_info(202)->v[10] == 1);
}

/* the mains signal on PB7 (pin 23): high for `high` of every 10 ms, from `from` to `to` (the chip of 1 MHz: a tick is a microsecond) */
static void ts_mains(uint64_t from, uint64_t to, unsigned high)
{
    uint64_t t;

    for (t = from; t < to; t += 100) {
        T.input[23] = t % 10000 < high;
        t_run(t + 99);
    }
}

/* the main chip's power-loss watch: the mains signal's two times, its kind, the loss */
static void test_snapmaker_main(void)
{
    TMsg *m;
    int n;

    ts_new();
    snprintf(T.k->mcu, sizeof(T.k->mcu), "stm32f103xe");
    t_configure(6);
    CMD(114, "config_power_loss_check", L(4), L(5000), L(25000), L(1000000), L(600000), L(20), L(3));
    CMD(120, "finalize_config", L(1));
    CHECK(!T.k->shutdown && T.pin[15] == 0);
    /* before the first 20 edges: nothing measured */
    ts_mains(1000, 60000, 7000);
    CMD(60001, "query_power_loss_status", L(4));
    m = t_last(KR_SM_PL_STATUS);
    CHECK(m && (uint32_t)m->v[1] == 0xffffffff && (uint32_t)m->v[2] == 0xffffffff && m->v[3] == 0xff && m->v[4] == 0 && m->v[5] == 1);
    /* 7 ms high, 3 ms low: 69 and 29 counts of a 10000th of a second, "230 V" */
    ts_mains(60100, 300000, 7000);
    CMD(300001, "query_power_loss_status", L(4));
    m = t_last(KR_SM_PL_STATUS);
    CHECK(m->v[1] == 69 && m->v[2] == 29 && m->v[3] == 1 && m->v[4] == 0);
    /* the report: at its clock and every interval after */
    ts_mains(300100, 2100000, 7000);
    CHECK(t_count(KR_SM_PL_REPORT) == 3 && t_last(KR_SM_PL_REPORT)->v[1] == 69 && t_last(KR_SM_PL_REPORT)->v[3] == 1);
    /* half and half: the other kind */
    ts_mains(2100000, 2200000, 5000);
    CMD(2200001, "query_power_loss_status", L(4));
    m = t_last(KR_SM_PL_STATUS);
    CHECK(m->v[1] == 49 && m->v[2] == 49 && m->v[3] == 0);
    /* the signal gone with no print marked: no loss */
    T.input[23] = 0;
    t_run(2300000);
    CMD(2300001, "query_power_loss_status", L(4));
    CHECK(t_last(KR_SM_PL_STATUS)->v[4] == 0 && T.pin[15] == 0);
    /* a print marked, the signal there: nothing; gone for 25 ms: the flag, PA15 */
    CMD(2300002, "enable_power_loss", L(4), L(1), L(77), L(0));
    ts_mains(2300100, 2400000, 7000);
    CMD(2400001, "query_power_loss_status", L(4));
    CHECK(t_last(KR_SM_PL_STATUS)->v[4] == 0);
    T.input[23] = 0;
    t_run(2420000);
    CHECK(T.pin[15] == 0);
    t_run(2430000);
    CMD(2430001, "query_power_loss_status", L(4));
    CHECK(t_last(KR_SM_PL_STATUS)->v[4] == 1 && T.pin[15] == 1 && !T.k->shutdown);
    /* the steppers as they are now: no model, said by name */
    n = t_count(KR_SM_PL_STEPPER_RESULT);
    CMD(2430002, "query_power_loss_stepper_info", L(4), L(0), L(0));
    CHECK(T.k->shutdown && strstr(T.k->error, "query_power_loss_stepper_info") && t_count(KR_SM_PL_STEPPER_RESULT) == n);
}
