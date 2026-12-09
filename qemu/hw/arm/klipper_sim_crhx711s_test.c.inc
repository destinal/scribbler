/*
 * Creality's own hx711s (klipper_sim_crhx711s.c.inc: the Ender-5 Max's leveling board) in the engine's
 * stand-alone test.  Included by klipper_sim_test.c.inc.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define TC_CONFIG   "config_hx711s oid=%c hx711_count=%c"
#define TC_ADD      "add_hx711s oid=%c index=%c clk_pin=%u sdo_pin=%u"
#define TC_QUERY    "query_hx711s oid=%c times_read=%hu"

static void test_crhx711s(void)
{
    TMsg *m;
    int i;

    t_new(true);
    t_configure(1);
    CMD(110, TC_CONFIG, L(0), L(4));
    /* said back: debug_hx711s oid, (oid, count, 0, 0) */
    m = t_last(KR_CR_HX711S_DEBUG);
    CHECK(t_count(KR_CR_HX711S_DEBUG) == 1 && m && m->v[1] == 0 && m->v[2] == 4 && m->v[3] == 0 && m->v[4] == 0);
    for (i = 0; i < 4; i++) {
        CMD(111 + i, TC_ADD, L(0), L(i), L(16 + i), L(i));
    }
    /* ... and (oid, index, clk_pin, sdo_pin) for each gauge */
    m = t_last(KR_CR_HX711S_DEBUG);
    CHECK(t_count(KR_CR_HX711S_DEBUG) == 5 && m && m->v[2] == 3 && m->v[3] == 19 && m->v[4] == 3);
    CMD(120, "finalize_config", L(1));
    CHECK(!T.k->shutdown);
    /* the clocks (16..19) are outputs held low; the data lines (0..3) inputs */
    CHECK(T.pin[16] == 0 && T.pin[19] == 0);
    for (i = 0; i < 4; i++) {
        T.gauge[i] = 2000 + i;
    }
    /* three readings of all four: the first 6.25 ms after the query, then one every 6.25 ms (the test's gauges always have a conversion) */
    CMD(1000, TC_QUERY, L(0), L(3));
    t_run(7249);
    CHECK(t_count(KR_CR_HX711S) == 0);
    t_run(7250);
    m = t_last(KR_CR_HX711S);
    /* the first: vd 0, "it" the milliseconds since the program started (no reading before), tr 3, nt its clock */
    CHECK(t_count(KR_CR_HX711S) == 1 && m && m->v[1] == 0 && m->v[2] == 7 && m->v[3] == 3 && m->v[4] == 7250);
    t_run(100000);
    CHECK(t_count(KR_CR_HX711S) == 3);
    m = t_last(KR_CR_HX711S);
    /* the last: 6 whole milliseconds after the one before, tr 1 */
    CHECK(m && m->v[0] == 0 && m->v[1] == 0 && m->v[2] == 6 && m->v[3] == 1 && m->v[4] == 19750);
    CHECK(m && m->v[5] == 2000 && m->v[6] == 2001 && m->v[7] == 2002 && m->v[8] == 2003);
    /* a first reading after a pause: the pause in milliseconds as a byte (286 -> 30) */
    CMD(300000, TC_QUERY, L(0), L(1));
    t_run(400000);
    m = t_last(KR_CR_HX711S);
    CHECK(t_count(KR_CR_HX711S) == 4 && m && m->v[2] == 30 && m->v[3] == 1 && m->v[4] == 306250);
    /* times_read 0 stops a run in progress, and sends nothing */
    CMD(500000, TC_QUERY, L(0), L(100));
    CMD(500500, TC_QUERY, L(0), L(0));
    t_run(700000);
    CHECK(t_count(KR_CR_HX711S) == 4);
    CHECK(!T.k->shutdown);
    /* more than four gauges, and a gauge past the count: the program shuts down */
    t_new(true);
    t_configure(1);
    CMD(110, TC_CONFIG, L(0), L(5));
    CHECK(T.k->shutdown);
    t_new(true);
    t_configure(1);
    CMD(110, TC_CONFIG, L(0), L(2));
    CMD(111, TC_ADD, L(0), L(2), L(16), L(0));
    CHECK(T.k->shutdown);
}
