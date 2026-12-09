/*
 * Creality's own dirzctl (klipper_sim_crdirzctl.c.inc: Z stepped by the Ender-5 Max's mainboard chip)
 * in the engine's stand-alone test.  Included by klipper_sim_test.c.inc.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define TD_CONFIG   "config_dirzctl oid=%c z_count=%c"
#define TD_ADD      "add_dirzctl oid=%c index=%c dir_pin=%u step_pin=%u dir_invert=%c step_invert=%c"
#define TD_RUN      "run_dirzctl oid=%c direct=%c step_us=%u step_cnt=%u"

static void test_crdirzctl(void)
{
    TMsg *m;

    t_new(true);
    t_configure(2);
    CMD(105, "config_analog_in", L(1), L(3));
    CMD(110, TD_CONFIG, L(0), L(2));
    CMD(111, TD_ADD, L(0), L(0), L(20), L(21), L(0), L(0));
    CMD(112, TD_ADD, L(0), L(1), L(22), L(23), L(1), L(0));
    /* said back: debug_dirzctl for the config and for each motor (oid, index, dir, step, the two inverts) */
    m = t_last(KR_CR_DIRZCTL_DEBUG);
    CHECK(t_count(KR_CR_DIRZCTL_DEBUG) == 3 && m && m->v[2] == 1 && m->v[3] == 22 && m->v[4] == 23 && m->v[5] == 1 && m->v[6] == 0);
    CMD(120, "finalize_config", L(1));
    CHECK(!T.k->shutdown);
    T.pin[20] = T.pin[22] = 1;                  /* as Klipper's stepper left the direction pins */
    T.k->pin_level[20] = T.k->pin_level[22] = 1;
    T.edges[21] = T.edges[23] = 0;
    /* ten pulses of 100 us: the first edge half a period after the command, answered with 9 still to make */
    CMD(1000, TD_RUN, L(0), L(1), L(100), L(10));
    CHECK(T.pin[20] == 1 && T.pin[22] == 0);
    CHECK(t_count(KR_CR_DIRZCTL) == 0 && T.edges[21] == 0);
    t_run(1050);
    m = t_last(KR_CR_DIRZCTL);
    CHECK(t_count(KR_CR_DIRZCTL) == 1 && T.edges[21] == 1 && m && m->v[0] == 0 && m->v[1] == 9 && m->v[2] == 1050);
    /* ... an edge every half period; after the last (19 half periods on) the answer 0 */
    t_run(1050 + 19 * 50 - 1);
    CHECK(t_count(KR_CR_DIRZCTL) == 1 && T.edges[21] == 19);
    t_run(1050 + 19 * 50);
    m = t_last(KR_CR_DIRZCTL);
    CHECK(t_count(KR_CR_DIRZCTL) == 2 && T.edges[21] == 20 && T.edges[23] == 20 && m && m->v[1] == 0 && m->v[2] == 2000);
    /* the direction pins are back where they were before the run */
    CHECK(T.pin[20] == 1 && T.pin[22] == 1);
    t_run(3000);
    CHECK(T.edges[21] == 20);
    /* step_cnt 0 asks a run to stop: it ends with the pulse being made, saying the pulses not made */
    CMD(5000, TD_RUN, L(0), L(0), L(100), L(1000));
    CHECK(T.pin[20] == 0 && T.pin[22] == 1);
    CMD(5460, TD_RUN, L(0), L(0), L(4), L(0));  /* (edges at 5050, 5100 ... 5450: the fifth pulse is half made) */
    CHECK(t_count(KR_CR_DIRZCTL) == 3);
    t_run(5500);
    m = t_last(KR_CR_DIRZCTL);
    CHECK(t_count(KR_CR_DIRZCTL) == 4 && m && m->v[1] == 995 && m->v[2] == 5500 && T.edges[21] == 30);
    t_run(20000);
    CHECK(t_count(KR_CR_DIRZCTL) == 4 && T.edges[21] == 30 && T.pin[20] == 1);
    /* and with no run going on, nothing; a run after it is a whole one */
    CMD(21000, TD_RUN, L(0), L(0), L(4), L(0));
    CHECK(t_count(KR_CR_DIRZCTL) == 4 && !T.k->shutdown);
    CMD(22000, TD_RUN, L(0), L(1), L(100), L(3));
    t_run(23000);
    CHECK(t_count(KR_CR_DIRZCTL) == 6 && T.edges[21] == 36);
    /* a run asked for during a run with another timer due before its next edge (an analogue input sampling
     * every 20 ticks): the new run takes over - its first-edge answer, its three pulses - and the analogue
     * input, cut out of the program's list of timers, is not heard of again */
    T.adc = 1000;
    CMD(24010, "query_analog_in", L(1), L(24100), L(20), L(8), L(300), L(0), L(65535), L(2));
    t_run(25000);
    CHECK(t_count(KR_ANALOG_IN_STATE) >= 2);
    CMD(25000, TD_RUN, L(0), L(1), L(100), L(50));
    t_run(25320);                               /* edges at 25050 ... 25300: 6 */
    {
        int edges = T.edges[21], said = t_count(KR_CR_DIRZCTL), adc;

        CHECK(edges == 36 + 6);
        CMD(25345, TD_RUN, L(0), L(0), L(100), L(3));   /* (the analogue input samples at 25340, then 25360) */
        CHECK(!T.k->hung && !T.k->shutdown && T.pin[20] == 0);
        adc = t_count(KR_ANALOG_IN_STATE);
        t_run(29000);
        m = t_last(KR_CR_DIRZCTL);
        CHECK(T.edges[21] == edges + 6 && t_count(KR_CR_DIRZCTL) == said + 2 && m && m->v[1] == 0);
        CHECK(t_count(KR_ANALOG_IN_STATE) == adc);
    }
    /* ... and with no other timer due before its next edge: Creality's program hangs - no shutdown said, no more
     * steps, no answer to anything */
    CMD(30000, TD_RUN, L(0), L(1), L(100), L(50));
    CMD(30200, TD_RUN, L(0), L(0), L(100), L(50));
    CHECK(!T.k->shutdown && T.k->hung);
    {
        int edges = T.edges[21], said = T.nmsg;

        t_run(60000);
        CMD(60000, "get_config");
        t_run(70000);
        CHECK(T.edges[21] == edges && T.nmsg == said);
    }
    /* more than four motors, and a motor past the fourth: the program shuts down */
    t_new(true);
    t_configure(1);
    CMD(110, TD_CONFIG, L(0), L(5));
    CHECK(T.k->shutdown);
    t_new(true);
    t_configure(1);
    CMD(110, TD_CONFIG, L(0), L(2));
    CMD(111, TD_ADD, L(0), L(4), L(20), L(21), L(0), L(0));
    CHECK(T.k->shutdown);
}
