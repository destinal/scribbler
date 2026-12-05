/*
 * Creality's count of the move queue's use (klipper_sim_moveq.c.inc) in the engine's stand-alone
 * test: the made-up dictionary's chip (1 MHz, a move queue of 16 places: 70 % is 11, 90 % 14,
 * 95 % 15) with one stepper.  Included by klipper_sim_test.c.inc.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

static void test_moveq(void)
{
    TMsg *m;
    int i;

    t_moveq = true;
    t_new(false);
    t_moveq = false;
    t_configure(2);
    CMD(110, "config_stepper", L(0), L(20), L(21), L(-1), L(0));
    /* not configured: no queue yet, epoch 0 */
    CMD(111, "get_move_queue_status");
    m = t_last(KR_MOVEQ_STATUS);
    CHECK(t_count(KR_MOVEQ_STATUS) == 1 && m && m->v[0] == 0 && m->v[1] == 0 && m->v[4] == 0 && m->v[5] == 1);
    /* get_config says ten places fewer than there are: -10 before the queue is made, 6 of 16 after */
    CMD(112, "get_config");
    CHECK(t_last(KR_CONFIG) && (int32_t)t_last(KR_CONFIG)->v[3] == -10);
    CMD(120, "finalize_config", L(1));
    CMD(121, "get_config");
    CHECK((int32_t)t_last(KR_CONFIG)->v[3] == 6);
    CMD(121, "get_move_queue_status");
    m = t_last(KR_MOVEQ_STATUS);
    CHECK(m->v[0] == 0 && m->v[1] == 16 && m->v[2] == 0 && m->v[3] == 0 && m->v[4] == 1 && m->v[5] == 1);
    /* ten moves of 100 steps, 100 ticks a step: the first begins at once (its place is given back), nine wait; nothing said */
    CMD(200, "reset_step_clock", L(0), L(1000));
    CMD(201, "set_next_step_dir", L(0), L(1));
    for (i = 0; i < 10; i++) {
        CMD(210 + i, "queue_step", L(0), L(100), L(100), L(0));
    }
    CHECK(t_count(KR_MOVEQ_STATUS) == 2);
    CMD(230, "get_move_queue_status");
    m = t_last(KR_MOVEQ_STATUS);
    CHECK(m->v[0] == 9 && m->v[2] == 10 && m->v[3] == 1 && m->v[4] == 1 && m->v[5] == 2);
    /* two more: 11 places taken, 70 % reached from below what was last said - the chip says so itself */
    CMD(231, "queue_step", L(0), L(100), L(100), L(0));
    CHECK(t_count(KR_MOVEQ_STATUS) == 3);
    CMD(232, "queue_step", L(0), L(100), L(100), L(0));
    m = t_last(KR_MOVEQ_STATUS);
    CHECK(t_count(KR_MOVEQ_STATUS) == 4 && m->v[0] == 11 && m->v[2] == 12 && m->v[3] == 1 && m->v[5] == 3);
    /* 12 and 13: nothing; 14 is 90 %, 15 is 95 % */
    CMD(233, "queue_step", L(0), L(100), L(100), L(0));
    CMD(234, "queue_step", L(0), L(100), L(100), L(0));
    CHECK(t_count(KR_MOVEQ_STATUS) == 4);
    CMD(235, "queue_step", L(0), L(100), L(100), L(0));
    CHECK(t_count(KR_MOVEQ_STATUS) == 5 && t_last(KR_MOVEQ_STATUS)->v[0] == 14);
    CMD(236, "queue_step", L(0), L(100), L(100), L(0));
    CHECK(t_count(KR_MOVEQ_STATUS) == 6 && t_last(KR_MOVEQ_STATUS)->v[0] == 15 && t_last(KR_MOVEQ_STATUS)->v[5] == 5);
    /* the moves are made: each one begun is a place given back; nothing is said on the way down */
    t_run(1000 + 16 * 100 * 100 + 500);
    CHECK(t_count(KR_MOVEQ_STATUS) == 6 && !T.k->shutdown);
    CMD(170000, "get_move_queue_status");
    m = t_last(KR_MOVEQ_STATUS);
    CHECK(m->v[0] == 0 && m->v[2] == 16 && m->v[3] == 16 && m->v[4] == 1 && m->v[5] == 6);
    /* a shutdown makes the queue empty: the counts start over, the epoch is one up */
    CMD(170100, "queue_step", L(0), L(100), L(100), L(0));
    CMD(170101, "queue_step", L(0), L(100), L(100), L(0));
    CMD(170102, "emergency_stop");
    CHECK(T.k->shutdown && T.k->move_epoch == 2 && T.k->step_taken == 0 && T.k->step_given == 0 && T.k->move_seq == 0 && T.k->moves == 0);
    /* a firmware without move_queue_status: get_config says the places there are */
    t_new(true);
    t_configure(2);
    CMD(110, "config_stepper", L(0), L(20), L(21), L(-1), L(0));
    CMD(120, "finalize_config", L(1));
    CMD(121, "get_config");
    CHECK(T.k->move_epoch == 1 && t_last(KR_CONFIG)->v[3] == 16);
}
