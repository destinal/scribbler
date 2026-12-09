/*
 * Creality's own "dirzctl" (klippy/extras/dirzctl.py of its Nebula firmware), for a simulated chip
 * (klipper_sim_families.c.inc includes this): the mainboard's chip steps the Z motors by itself, a
 * count of pulses at a steady rate.  The Ender-5 Max (F004) configures it on its mainboard
 * ([dirzctl] use_mcu: mcu); its own probing (prtouch_v2) never runs it, only the G-code DIRZCTL and
 * the older prtouch module do.
 *
 *   config_dirzctl oid z_count                         the Z motors, at most 4
 *   add_dirzctl oid index dir_pin step_pin dir_invert step_invert
 *                                                      one motor: its pins, as Klipper's stepper has them
 *   run_dirzctl oid direct step_us step_cnt            step_cnt pulses, one every step_us, direct 1 or 0
 *   result_dirzctl oid step tick                       the pulses still to make and the chip's clock
 *   debug_dirzctl oid arg[0..5]                        what config_ and add_dirzctl were given, said back
 *
 * As the handlers in Creality's program for the Ender-5 Max's mainboard do (mcu0_001_G32 build 005; read in
 * its disassembly: run_dirzctl 0x08003e40, its timer 0x08004288, its task 0x08007168 - no code of it is here),
 * and as that program did, emulated, on its lines and pins (recorded twice: with every signal captured, and
 * with none):
 *   - config_dirzctl answers debug_dirzctl (oid, z_count and four words left over from earlier commands -
 *     sent as 0 here); more than 4 motors: shutdown "Max of 4 Z AXIS".  add_dirzctl answers debug_dirzctl
 *     (oid, index, dir_pin, step_pin, dir_invert, step_invert), makes the direction pin an output at 0 and
 *     the step pin one at step_invert; an index above 3: shutdown "Set direct z ctl maximum count".
 *   - run_dirzctl with step_cnt above 0 notes each direction pin's level, sets it to direct != dir_invert,
 *     and starts a timer half a step_us from now (the half period in ticks is (step_us / 1e6 * CLOCK_FREQ)
 *     halved, rounded down).  Every half period all step pins are toggled: a pulse is two edges.  At the
 *     first edge result_dirzctl says step = step_cnt - 1 (16 bits of it) with the clock; at the last edge
 *     step = 0 with the clock, and the direction pins go back to the levels noted.  (100 pulses at 1500 us:
 *     0.14925 s between the two answers.)
 *   - run_dirzctl with step_cnt 0 asks a run to stop: at the end of the pulse then being made the run ends as
 *     above, its answer saying the pulses not made.  With no run going on it only leaves the request standing
 *     until the next run starts (which clears it).
 *   - run_dirzctl with step_cnt above 0 WHILE A RUN GOES ON: the program does all of the above again (so the
 *     levels it notes for the direction pins are the run's own) and queues its timer a second time WITHOUT
 *     taking it out first (run: sched_add_timer with no sched_del_timer before it), its wake-up moved to half
 *     a period from now.  What that does to the program's list of timers, read from Klipper's sched.c as this
 *     build has it, depends on what else waits in the list:
 *     - no other timer due between the dirzctl timer's old wake-up and its new one: the timer is linked to
 *       ITSELF (a ring of one; every timer after it is cut off).  At its next turn it makes one more edge and
 *       the program then loops in the timer interrupt for good, looking for the timer's place behind itself.
 *       No answer, no steps, no reading of the line (Klipper: "Lost communication with MCU 'mcu'"), and a
 *       FIRMWARE_RESTART does not reach it.  Only a reset of the chip ends it.  The same here (ks_hang()),
 *       but for that one last edge.
 *     - another timer due in between: the dirzctl timer is linked in a second time behind the last of those,
 *       and from its first place the list now goes straight to what follows them - the timers in between are
 *       cut out of the list and never run again (until whatever owns them queues them anew).  The run goes
 *       on as the NEW run: its first-edge answer, its count, its end.
 *     Measured on the emulated chip with Creality's program (mcu0_005, no signal captured), DIRZCTL 2000
 *     pulses at 1500 us and a second DIRZCTL 0.3-0.7 s later, eight times: three times the second run took
 *     over where the first was (355 + 100 pulses, 349 + 100, 415 up and 100 back down) and Klipper stayed
 *     ready, later runs as ever; five times the pulses ended at the second command and Klipper lost the
 *     chip ("Lost communication with MCU 'mcu'"), ready again only after a chip reset and FIRMWARE_
 *     RESTART.  What the timers cut out of the list were in the three, was not looked for.
 *     Which of the two comes depends on the timers waiting at that moment; here it is decided by the
 *     timers THIS engine has waiting, which are not the program's one for one - so the same command at the
 *     same moment may go the other way here than on the chip.  The timers cut out: only those of the
 *     firmware's objects here (an analogue input's, an end switch's ...), not the engine's own.
 * Not modelled: the few microseconds each edge comes later than the one before plus half a period (the
 * program times each from when its timer ran, not from when it was due).  The steps do not change Klipper's
 * stepper position in the chip (Klipper sets the position anew afterwards), as on the real one.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_CR_DIRZCTL, "result_dirzctl oid=%c step=%u tick=%u");
KS_RESPONSE(KR_CR_DIRZCTL_DEBUG, "debug_dirzctl oid=%c arg[0]=%u arg[1]=%u arg[2]=%u arg[3]=%u arg[4]=%u arg[5]=%u");

#define KS_DZ_MAX   4

typedef struct KsCrDz {             /* Creality's dirzctl: Z stepped by the chip */
    int n, dir[KS_DZ_MAX], step[KS_DZ_MAX], dir_inv[KS_DZ_MAX], step_inv[KS_DZ_MAX];
    bool have[KS_DZ_MAX];           /* add_dirzctl came for it */
    uint8_t dir_was[KS_DZ_MAX];     /* the direction pins' levels before the run */
    bool run;
    bool stop;                      /* a stop was asked for (step_cnt 0) */
    uint32_t edges, total;          /* edges still to make; of the whole run */
    uint64_t half;                  /* half a period, ticks */
} KsCrDz;

static void ks_crdz_stop(KSim *k, KsObj *o);

KS_KIND(KO_CRDZ, ks_crdz_stop, NULL, sizeof(KsCrDz));
#define ks_crdz(o)  ((KsCrDz *)(o)->x)

static void ks_crdz_stop(KSim *k, KsObj *o)
{
    ks_crdz(o)->run = false;
}

/* the run ends: said with the pulses not made, the direction pins as they were */
static void ks_crdz_end(KSim *k, KsObj *o)
{
    KsCrDz *d = ks_crdz(o);
    int i;

    d->run = false;
    d->stop = false;
    KS_SEND(k, KR_CR_DIRZCTL, o->oid, (d->edges >> 1) & 0xffff, (uint32_t)k->now);
    for (i = 0; i < d->n; i++) {
        if (d->have[i]) {
            ks_pin_out(k, d->dir[i], d->dir_was[i]);
        }
    }
}

/* every half period: an edge on every motor's step pin */
static void ks_crdz_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsCrDz *d = ks_crdz(o);
    uint32_t before;
    int i;

    if (!d->run) {
        return;
    }
    for (i = 0; i < d->n; i++) {
        if (d->have[i]) {
            ks_pin_out(k, d->step[i], !k->pin_level[d->step[i] & 0xff]);
        }
    }
    before = d->edges--;
    if (!(d->edges & 1)) {
        k->steps++;                 /* a whole pulse */
    }
    if (!d->edges || (!(d->edges & 1) && d->stop)) {
        ks_crdz_end(k, o);
        return;
    }
    if (before == d->total) {
        KS_SEND(k, KR_CR_DIRZCTL, o->oid, (d->edges >> 1) & 0xffff, (uint32_t)k->now);
    }
    ks_timer_set(k, tm, tm->t + d->half);
}

static void ks_cr_config_dirzctl(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o;

    if (ks_have(k, KR_CR_DIRZCTL_DEBUG)) {
        KS_SEND(k, KR_CR_DIRZCTL_DEBUG, a[0] & 0xff, a[0], a[1], 0, 0, 0, 0);
    }
    o = ks_obj_new(k, a[0], KO_CRDZ);
    if (!o) {
        return;
    }
    if (a[1] < 0 || a[1] > KS_DZ_MAX) {
        ks_shutdown(k, "Max of 4 Z AXIS");
        return;
    }
    o->tm.fn = ks_crdz_event;
    ks_crdz(o)->n = a[1];
}

static void ks_cr_add_dirzctl(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_CRDZ);
    KsCrDz *d;

    if (!o) {
        return;
    }
    if (ks_have(k, KR_CR_DIRZCTL_DEBUG)) {
        KS_SEND(k, KR_CR_DIRZCTL_DEBUG, o->oid, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
    if (a[1] < 0 || a[1] >= KS_DZ_MAX) {
        ks_shutdown(k, "Set direct z ctl maximum count");
        return;
    }
    d = ks_crdz(o);
    d->dir[a[1]] = a[2];
    d->step[a[1]] = a[3];
    d->dir_inv[a[1]] = !!a[4];
    d->step_inv[a[1]] = !!a[5];
    d->have[a[1]] = true;
    ks_pin_out(k, a[2], 0);
    ks_pin_out(k, a[3], !!a[5]);
}

static void ks_cr_run_dirzctl(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_CRDZ);
    KsCrDz *d;
    int i;
    bool was;

    if (!o) {
        return;
    }
    d = ks_crdz(o);
    if (a[3] == 0) {
        d->stop = true;
        return;
    }
    was = d->run;
    d->stop = false;
    for (i = 0; i < d->n; i++) {
        if (d->have[i]) {
            d->dir_was[i] = k->pin_level[d->dir[i] & 0xff];
            ks_pin_out(k, d->dir[i], (!!a[1]) != d->dir_inv[i]);
        }
    }
    d->half = (uint64_t)((double)(uint32_t)a[2] / 1e6 * k->freq) >> 1;
    d->edges = d->total = (uint32_t)a[3] * 2;
    d->run = true;
    if (was) {
        /* queued a second time: see the top of this file */
        uint64_t old = o->tm.t, wake = k->now + d->half;
        bool first = k->nheap && k->heap[0] == &o->tm;
        KsTimer *cut[16];
        int ncut = 0, between = 0;

        for (i = 0; i < k->nheap; i++) {
            KsTimer *tm = k->heap[i];

            if (tm != &o->tm && tm->t > old && tm->t <= wake) {
                between++;
                if (tm->obj && ncut < (int)(sizeof(cut) / sizeof(cut[0]))) {
                    cut[ncut++] = tm;
                }
            }
        }
        if (!between) {
            ks_hang(k, "run_dirzctl during a run, no other timer due before its next edge - Creality's program links its timer "
                       "to itself and loops in the timer interrupt for good");
            return;
        }
        for (i = 0; i < ncut; i++) {
            ks_timer_del(k, cut[i]);
        }
        if (first) {
            return;                 /* the list's first: it runs when it was due */
        }
        ks_timer_set(k, &o->tm, wake);
        return;
    }
    ks_timer_set(k, &o->tm, k->now + d->half);
}

/* ---- what this family registers ---- */

static KsRsp *const ks_crdirzctl_rsps[] = {
    KR_CR_DIRZCTL,
    KR_CR_DIRZCTL_DEBUG,
    NULL
};

static const KsCmd ks_crdirzctl_cmds[] = {
    { "config_dirzctl oid=%c z_count=%c", ks_cr_config_dirzctl },
    { "add_dirzctl oid=%c index=%c dir_pin=%u step_pin=%u dir_invert=%c step_invert=%c", ks_cr_add_dirzctl },
    { "run_dirzctl oid=%c direct=%c step_us=%u step_cnt=%u", ks_cr_run_dirzctl },
    { NULL }
};

KSIM_REGISTER(crdirzctl, ks_crdirzctl_cmds, ks_crdirzctl_rsps, NULL);
