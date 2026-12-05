/*
 * Creality's limit_pos_detect (klipper_sim_limitpos.c.inc) in the engine's stand-alone test: the
 * made-up dictionary's chip (1 MHz) with the Z test's first motor and its switch (a step is an edge
 * on the step pin, towards the switch while the direction pin is high).  Included by
 * klipper_sim_test.c.inc after klipper_sim_zalign_test.c.inc.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define TLP_QUERY    "query_limit_pos_detect oid=%c step_pin=%c dir_pin=%c move_dir=%c endstop_pin=%c es_untrig=%c speed=%u"

static void test_limitpos(void)
{
    TMsg *m;
    int pos;

    tz_new(true);
    TZ.at[0] = 6000;
    t_configure(4);
    CMD(110, "config_limit_pos_detect", L(1));
    CMD(111, "config_digital_out", L(2), L(TZ_DIR0), L(0), L(0), L(0));
    CMD(120, "finalize_config", L(1));
    CHECK(!T.k->shutdown);
    /* 6000 steps to the switch at 100 ticks a step: the answer at once, one report on the way (after half a second), the end */
    CMD(1000, TLP_QUERY, L(1), L(TZ_STEP0), L(TZ_DIR0), L(1), L(TZ_SW0), L(0), L(100));
    m = t_last(KR_LPD_STATUS);
    CHECK(t_count(KR_LPD_STATUS) == 1 && m && m->v[0] == 1 && m->v[1] == 0 && m->v[2] == 0);
    CHECK(T.pin[TZ_DIR0] == 1 && T.pin[TZ_STEP0] == 0);
    t_run(1000 + 100 * 100 + 50);
    CHECK(TZ.pos[0] == 100 && t_count(KR_LPD_STATUS) == 1);
    t_run(1000 + 5200 * 100 + 50);
    m = t_last(KR_LPD_STATUS);
    CHECK(t_count(KR_LPD_STATUS) == 2 && m->v[1] == 0 && m->v[2] == 5002);
    t_run(1000 + 6000 * 100 + 50);
    m = t_last(KR_LPD_STATUS);
    CHECK(TZ.pos[0] == 6000 && TZ.steps[0] == 6000 && t_count(KR_LPD_STATUS) == 3 && m->v[1] == 1 && m->v[2] == 6000);
    /* over: the direction pin as it was, no more steps, nothing more said */
    CHECK(T.pin[TZ_DIR0] == 0);
    t_run(3000000);
    CHECK(TZ.steps[0] == 6000 && t_count(KR_LPD_STATUS) == 3 && !T.k->shutdown);
    /* the other way, the switch's resting level given as high: the first step, off the switch, ends it */
    CMD(3000100, TLP_QUERY, L(1), L(TZ_STEP0), L(TZ_DIR0), L(0), L(TZ_SW0), L(1), L(100));
    t_run(3000100 + 150);
    m = t_last(KR_LPD_STATUS);
    CHECK(TZ.pos[0] == 5999 && t_count(KR_LPD_STATUS) == 5 && m->v[1] == 1 && m->v[2] == 1);
    /* away from the switch nothing ends it: it steps on, reporting every half second, until a new query.  (The step pin
       stood high after the one step before: driving it low at the start is an edge, a step the count does not have.) */
    CMD(3001000, TLP_QUERY, L(1), L(TZ_STEP0), L(TZ_DIR0), L(0), L(TZ_SW0), L(0), L(1000));
    t_run(3001000 + 1600 * 1000 + 50);
    m = t_last(KR_LPD_STATUS);
    CHECK(TZ.pos[0] == 5998 - 1600 && m->v[2] == 1504 && t_count(KR_LPD_STATUS) == 5 + 1 + 3 && m->v[1] == 0 && !T.k->shutdown);
    /* a shutdown ends a run */
    CMD(4700000, "emergency_stop");
    pos = TZ.pos[0];
    t_run(4900000);
    CHECK(T.k->shutdown && TZ.pos[0] == pos && pos <= 5998 - 1600 - 98 && pos >= 5998 - 1600 - 99);
    /* the firmware's test of its arguments: the direction pin's or the switch's number 0 */
    tz_new(true);
    t_configure(4);
    CMD(110, "config_limit_pos_detect", L(1));
    CMD(120, "finalize_config", L(1));
    CMD(1000, TLP_QUERY, L(1), L(TZ_STEP0), L(0), L(1), L(TZ_SW0), L(0), L(100));
    CHECK(T.k->shutdown && t_count(KR_LPD_STATUS) == 0);
    /* an oid of another kind */
    tz_new(true);
    t_configure(4);
    CMD(110, "config_z_align", L(1));
    CMD(120, "finalize_config", L(1));
    CMD(1000, TLP_QUERY, L(1), L(TZ_STEP0), L(TZ_DIR0), L(1), L(TZ_SW0), L(0), L(100));
    CHECK(T.k->shutdown);
}
