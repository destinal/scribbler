/*
 * Creality's limit_pos_detect (the SPARKX i7 and i8, the Ender-3 V4, in the K3's dictionary too):
 * the chip steps one motor by itself until a pin changes and says how many steps that took.
 * The i7 finds its filament cutter's lever with it (CUT_POS_DETECT, the screen's "cutter
 * calibration": the X motor towards the lever until the X driver's DIAG line rises).  For the
 * simulated chip (klipper_sim.c.inc).
 *
 * Written from: klippy/extras/limit_pos_detect.py as it is on the i7's image (what Klipper sends
 * and how it reads the answers; Creality ships it as source), and the compiled firmware read as
 * data (the i7's mcu0_110_G31-mcu0_028: the two command handlers, the timer and the task behind
 * them).  No code of theirs is in here.
 *
 * config_limit_pos_detect oid: makes the oid.
 * query_limit_pos_detect oid step_pin dir_pin move_dir endstop_pin es_untrig speed: a run begins.
 *   - dir_pin 0 or endstop_pin 0 (PA0, as the firmware numbers pins) stops the chip with "query_limit_pos_detect speed
 *     and distance are invalid": the firmware tests those two, whatever its message says;
 *   - the step pin is driven low, the direction pin to move_dir (its level before is kept), the end switch's pin made an
 *     input pulled to es_untrig; the count of steps starts at 0;
 *   - it is answered at once with limit_pos_detect_status flag=0 step_num=0;
 *   - every `speed` ticks: one edge on the step pin (a step: these builds step on both edges), the count one up, the
 *     switch's pin read once - no filter: a level other than es_untrig ends the run: the direction pin goes back to what
 *     it was, limit_pos_detect_status flag=1 step_num=<count>;
 *   - while it runs, limit_pos_detect_status flag=0 with the count so far every half second (60000000 ticks of the
 *     firmware's 120 MHz; here half the chip's clock frequency).
 *   Nothing else ends a run: no distance limit and no time limit (Klipper gives up after its `timeout` and the motor
 *   steps on - as the firmware has it), and the stepper's own position is not touched.  A second query while one runs
 *   starts over.
 * Left out: the firmware steps in a task its timer wakes, so a busy chip steps late; here a step is on its tick.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_LPD_STATUS, "limit_pos_detect_status oid=%c flag=%i step_num=%i");

typedef struct KsLpd {
    int step_pin, dir_pin, switch_pin;
    uint8_t untrig, kept_dir;
    bool run;
    uint32_t interval, count;
    uint64_t report;
} KsLpd;

static void ks_lpd_stop(KSim *k, KsObj *o);
KS_KIND(KO_LPD, ks_lpd_stop, NULL, sizeof(KsLpd));
#define ks_lpd(o)   ((KsLpd *)(o)->x)

static void ks_lpd_stop(KSim *k, KsObj *o)
{
    ks_lpd(o)->run = false;
}

static void ks_lpd_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsLpd *l = ks_lpd(o);
    bool hit;

    if (!l->run) {
        return;
    }
    ks_pin_out(k, l->step_pin, !k->pin_level[l->step_pin & 0xff]);
    l->count++;
    k->steps++;
    hit = (k->hw.pin_in(k->hw.opaque, l->switch_pin) > 0) != (l->untrig != 0);
    if (hit) {
        ks_pin_out(k, l->dir_pin, l->kept_dir);
        l->run = false;
    }
    if (hit || k->now > l->report) {
        l->report = k->now + (uint64_t)(k->freq / 2);
        KS_SEND(k, KR_LPD_STATUS, o->oid, hit, l->count);
    }
    if (l->run) {
        ks_timer_set(k, tm, tm->t + l->interval);
    }
}

static void ks_config_limit_pos_detect(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_obj_new(k, a[0], KO_LPD);
}

/* a[] is oid, step_pin, dir_pin, move_dir, endstop_pin, es_untrig, speed */
static void ks_query_limit_pos_detect(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_LPD);
    KsLpd *l;

    if (!o) {
        return;
    }
    l = ks_lpd(o);
    ks_timer_del(k, &o->tm);
    l->run = false;
    if (!(uint32_t)a[2] || !(uint32_t)a[4]) {
        ks_shutdown(k, "query_limit_pos_detect speed and distance are invalid");
        return;
    }
    if (!(uint32_t)a[6]) {
        /* (the firmware's timer would come again at the very tick it ran at) */
        ks_shutdown(k, "Rescheduled timer in the past");
        return;
    }
    l->step_pin = a[1] & 0xff;
    l->dir_pin = a[2] & 0xff;
    l->switch_pin = a[4] & 0xff;
    l->untrig = a[5] != 0;
    l->interval = a[6];
    l->count = 0;
    ks_pin_out(k, l->step_pin, 0);
    l->kept_dir = k->pin_level[l->dir_pin];
    k->hw.pin_input(k->hw.opaque, l->switch_pin, l->untrig);
    ks_pin_out(k, l->dir_pin, a[3] != 0);
    l->run = true;
    o->tm.fn = ks_lpd_event;
    o->tm.obj = o;
    l->report = k->now + l->interval + (uint64_t)(k->freq / 2);
    ks_timer_set(k, &o->tm, k->now + l->interval);
    KS_SEND(k, KR_LPD_STATUS, o->oid, 0, 0);
}

static KsRsp *const ks_limitpos_rsps[] = { KR_LPD_STATUS, NULL };

static const KsCmd ks_limitpos_cmds[] = {
    { "config_limit_pos_detect oid=%c", ks_config_limit_pos_detect },
    { "query_limit_pos_detect oid=%c step_pin=%c dir_pin=%c move_dir=%c endstop_pin=%c es_untrig=%c speed=%u", ks_query_limit_pos_detect },
    { NULL }
};

KSIM_REGISTER(limitpos, ks_limitpos_cmds, ks_limitpos_rsps, NULL);
