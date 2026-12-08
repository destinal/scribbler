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
    for (i = 0; i < 4; i++) {
        CMD(111 + i, TC_ADD, L(0), L(i), L(16 + i), L(i));
    }
    CMD(120, "finalize_config", L(1));
    CHECK(!T.k->shutdown);
    /* the clocks (16..19) are outputs held low; the data lines (0..3) inputs */
    CHECK(T.pin[16] == 0 && T.pin[19] == 0);
    for (i = 0; i < 4; i++) {
        T.gauge[i] = 2000 + i;
    }
    /* three readings of all four, about a millisecond apart, then nothing more */
    CMD(1000, TC_QUERY, L(0), L(3));
    t_run(10000);
    CHECK(t_count(KR_CR_HX711S) == 3);
    m = t_last(KR_CR_HX711S);
    CHECK(m && m->v[0] == 0 && m->v[1] == 0 && m->v[3] == 0);
    CHECK(m && m->v[5] == 2000 && m->v[6] == 2001 && m->v[7] == 2002 && m->v[8] == 2003);
    CHECK(m && m->v[2] >= 1 && m->v[2] <= 2 && m->v[4] > 1000 && m->v[4] < 10000);
    /* times_read 0 stops a run in progress */
    CMD(20000, TC_QUERY, L(0), L(100));
    CMD(20500, TC_QUERY, L(0), L(0));
    t_run(40000);
    CHECK(t_count(KR_CR_HX711S) == 3);
    CHECK(!T.k->shutdown);
}
