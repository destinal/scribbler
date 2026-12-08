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
    uint64_t t0;

    t_new(true);
    t_configure(1);
    CMD(110, TD_CONFIG, L(0), L(2));
    CMD(111, TD_ADD, L(0), L(0), L(20), L(21), L(0), L(0));
    CMD(112, TD_ADD, L(0), L(1), L(22), L(23), L(1), L(0));
    CMD(120, "finalize_config", L(1));
    CHECK(!T.k->shutdown);
    T.edges[21] = T.edges[23] = 0;
    /* ten pulses, the first at once: answered with 9 still to make, then 0 after the last */
    CMD(1000, TD_RUN, L(0), L(1), L(100), L(10));
    CHECK(T.pin[20] == 1 && T.pin[22] == 0);
    CHECK(t_count(KR_CR_DIRZCTL) == 1);
    m = t_last(KR_CR_DIRZCTL);
    CHECK(m && m->v[0] == 0 && m->v[1] == 9);
    t0 = m ? m->v[2] : 0;
    t_run(1000 + 100 * 9 + 50);
    CHECK(t_count(KR_CR_DIRZCTL) == 2 && T.edges[21] == 20 && T.edges[23] == 20);
    m = t_last(KR_CR_DIRZCTL);
    CHECK(m && m->v[1] == 0 && m->v[2] > t0);
    /* the direction pins stay as the run set them */
    t_run(3000);
    CHECK(T.pin[20] == 1 && T.pin[22] == 0);
    /* step_cnt 0 stops a run: answered with the pulses still to make (5 made by 5450) */
    CMD(5000, TD_RUN, L(0), L(0), L(100), L(1000));
    CHECK(T.pin[20] == 0 && T.pin[22] == 1);
    CMD(5450, TD_RUN, L(0), L(0), L(4), L(0));
    m = t_last(KR_CR_DIRZCTL);
    CHECK(t_count(KR_CR_DIRZCTL) == 4 && m && m->v[1] == 995);
    t_run(20000);
    CHECK(t_count(KR_CR_DIRZCTL) == 4 && T.edges[21] == 30);
    /* and with no run going on, nothing */
    CMD(21000, TD_RUN, L(0), L(0), L(4), L(0));
    CHECK(t_count(KR_CR_DIRZCTL) == 4 && !T.k->shutdown);
    /* a run asked for during a run: the real chip stopped answering; this one shuts down */
    CMD(30000, TD_RUN, L(0), L(1), L(100), L(50));
    CMD(30200, TD_RUN, L(0), L(0), L(100), L(50));
    CHECK(T.k->shutdown);
}
