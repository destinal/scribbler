/*
 * Creality's count of the move queue's use (the SPARKX i7's mainboard and tool head chips,
 * firmware of 2026): Klipper asks `get_move_queue_status` every half second, every 50 ms in a
 * print, and holds queue_step commands back while the queue is nearly full
 * (klippy/motion_queue_guard.py, "admission").  For the simulated chip (klipper_sim.c.inc), which
 * keeps the counts (KSim.step_taken and the members beside it).
 *
 * Written from: klippy/mcu.py and klippy/motion_queue_guard.py as they are on the i7's image (what
 * Klipper asks and what it takes each number for; Creality ships them as source), and the compiled
 * firmware read as data (the i7's mcu0_110_G31-mcu0_028: the command's handler and the places that
 * change the numbers it says).  No code of theirs is in here.
 *
 * move_queue_status used total step_allocated step_released epoch seq:
 *   used            places of the move queue taken now (steps and output updates that wait);
 *   total           how many there are (get_config's move_count);
 *   step_allocated  queue_step commands taken since the queue was last made empty - also one that is dropped at once
 *                   because its stepper waits for a new clock after a homing trigger;
 *   step_released   step moves given back since then (begun, or thrown away when a stepper is stopped);
 *   epoch           how often the queue was made empty since the chip started: at finalize_config and at each shutdown;
 *   seq             one up with each move_queue_status.
 * It is sent in answer to get_move_queue_status, and by the chip itself when a place is taken and
 *   - the use reaches 70 % of the queue, 90 % or 95 % from below what the last status said, or
 *   - it is at 70 % or more and 50 places away from what the last status said (10 places at 90 % or more).
 * get_config: this firmware says ten places fewer in move_count than the queue has (and what move_queue_status says
 * in `total`) - also before it is configured, when the queue has none: the number then reads as -10.
 * Left out: the line "allocMax=%u usedMax=%u" the firmware prints (Klipper's log only) when the queue is made empty.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_MOVEQ_STATUS, "move_queue_status used=%u total=%u step_allocated=%u step_released=%u epoch=%u seq=%u");

static void ks_moveq_say(KSim *k)
{
    k->move_seq++;
    k->move_said = k->moves;
    KS_SEND(k, KR_MOVEQ_STATUS, k->moves, k->move_count, k->step_taken, k->step_given, k->move_epoch, k->move_seq);
}

/* a place of the move queue was taken (the engine calls this) */
static void ks_moveq_taken(KSim *k)
{
    uint32_t used = k->moves, total = k->move_count, said = k->move_said;
    uint32_t t70 = total * 70 / 100, t90 = total * 90 / 100, t95 = total * 95 / 100;
    uint32_t away = used > said ? used - said : said - used;
    bool say;

    if (used > k->move_peak) {
        k->move_peak = used;
    }
    if (!ks_have(k, KR_MOVEQ_STATUS)) {
        return;
    }
    if (t70 > said && used >= t70) {
        say = true;
    } else if (t90 > said ? used >= t90 : t95 > said && used >= t95) {
        say = true;
    } else if (t90 > said || used < t90) {
        say = used >= t70 && away > 49;
    } else {
        say = away > 9;
    }
    if (say) {
        ks_moveq_say(k);
    }
}

/* get_config's move_count (the engine calls this): ten fewer in a firmware that has move_queue_status */
static int64_t ks_moveq_config_count(KSim *k)
{
    int64_t count = k->configured ? k->move_count : 0;

    return ks_have(k, KR_MOVEQ_STATUS) ? count - 10 : count;
}

/* the move queue is made empty: finalize_config, a shutdown of a configured chip (the engine calls this) */
static void ks_moveq_empty(KSim *k)
{
    if (!k->move_count) {
        return;
    }
    k->move_peak = k->move_said = k->move_seq = 0;
    k->step_taken = k->step_given = 0;
    k->move_epoch++;
}

static void ks_get_move_queue_status(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_moveq_say(k);
}

static KsRsp *const ks_moveq_rsps[] = { KR_MOVEQ_STATUS, NULL };

static const KsCmd ks_moveq_cmds[] = {
    { "get_move_queue_status", ks_get_move_queue_status },
    { NULL }
};

KSIM_REGISTER(moveq, ks_moveq_cmds, ks_moveq_rsps, NULL);
