/*
 * Creality's additions to Klipper's chip firmware on its boards from the Hi on (the Hi, the K2
 * family): the chip levels a two-motor Z by itself (z_align), copies one pin onto another
 * (ioRemap) and says what it drives a pin to (query_gpio_status).  For the simulated chip
 * (klipper_sim.c.inc).
 *
 * Creality's Klipper releases for these printers (github.com/CrealityOfficial/Hi_Klipper and
 * K2_Series_Klipper) have this code compiled, not as source: src/z_align.o, src/z_upsafe.o and
 * src/remap_io.o (ARM object files that keep their names and debug information; the Hi's
 * repository's z_align.o is the K2's), each beside a stub that only declares the commands
 * (src/z_align_compile.c, z_upsafe_compile.c, remap_io_compile.c).  What IS published as
 * source is Klipper's side: klippy/extras/z_align.py and io_remap.py in both repositories.
 * Written from: those two files as they are on the printers' images (what Klipper sends and
 * how it reads the answers), what the emulated chips said on their lines, and the compiled
 * firmware read as data (the Hi's mcu0_110_G32 and noz0_110_G30, the K2's mcu0_110_G32
 * 1.1.0.48: the handlers and the two tasks behind them).  query_finetuning was read in the
 * K2's shipped firmware and in the published z_align.o (which names its functions and its
 * structure's members); the two do the same.  The other published objects were not compared
 * with the models.  No code of theirs is in here.
 *
 * z_align.  config_z_align makes the oid, config_z_align_add names a motor of it: its step and
 * direction pins (the same pins Klipper's stepper has), the direction pin's level that moves
 * AWAY from the motor's limit switch (zd_up), the switch's pin and its level while NOT
 * triggered (zes_untrig).  query_z_align enable=1 starts a run and is answered at once with
 * z_align_status; while it runs the chip says z_align_status every half second (flag 0) and
 * once more when it is over (flag 1; the K2's firmware: 2 when it gave up).  deltaError1 is how
 * many more steps the second motor needed than the first to reach its switch.  One step is one
 * edge on the step pin, every quickSpeed or slowSpeed ticks; the stepper's own position is not
 * touched (Klipper sets it anew afterwards).
 *   The Hi's form (two Z motors, a switch each):
 *     - no switch triggered at the start: towards the switches at quickSpeed, each motor until
 *       its own switch has read triggered filterCnt times running (it then waits for the other);
 *       then away, risingDist steps and on until the first motor's switch lets go; then towards
 *       again at slowSpeed, each to its switch: deltaError1 is taken there; away and towards
 *       again, and so on until the third measurement, after which the direction pins go back to
 *       what they were and it is over.  (Every measuring approach is followed by a rise and an
 *       approach that only brings the motors back to the switches: six slow approaches in all.)
 *     - a switch triggered at the start: away first (at slowSpeed), then as above.
 *   The K2's form (one Z motor configured; safeDist more): the same, but a rise is over when
 *     every motor has made risingDist steps - a switch still triggered then ends the run with
 *     flag 2 - the run ends after the second measurement, and motors that come more than
 *     safeDist steps apart on an approach end it with flag 2.  z_align_force_stop ends a run.
 *     NOT SEEN on a printer: the K2's Klipper configures it and did not start a run in the
 *     recorded runs; the stand-alone test is all that tries it.
 * z_align_up (the Hi only; UP_SAFE_Z): towards the switches at quickSpeed for risingDist steps
 *   or until a switch triggers, then flag 1.
 * query_finetuning (the K2's firmware; Creality's GET_MAX_Z): see ks_query_finetuning().  NOT
 *   SEEN on a printer: the stand-alone test is all that tries it.
 * Not modelled: query_z_align2 (the Hi's shipped firmware only; neither repository's z_align.py
 *   sends it): its handler sets the direction pins to "away" and then toggles the step pins
 *   in a loop it never leaves - the chip answers nothing more.  A command of the factory's, as
 *   it seems; here it has no model, and a chip sent it says so and stops.
 *
 * ioRemap (the Hi's tool head: the X end switch on PB0 shown on the wire the mainboard reads,
 * PA15).  config_ioRemap: the source pin as an input, the copy's pin driven to remap_def.
 * operation_ioRemap operation=1: every periodTicks (0: 1200 ticks, 10 us) the source is read;
 * while it is at its resting level (src_pullup) the copy is at remap_def, once it has been
 * away from it more than filterNum readings running (0: 5) the copy is the other level.
 * operation=0: the copy back to remap_def.  Both are answered with query_ioRemap (sta: the
 * resting level), and while it runs query_ioRemap comes every 50000 readings with the level
 * read.  The model reads the source at that period as the firmware does.
 *
 * query_gpio_status: gpio_status with the pin's bit of the port's OUTPUT register - what the
 * chip last drove the pin to, not what is on it.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_ZA_STATUS, "z_align_status oid=%c flag=%i deltaError1=%i");
KS_RESPONSE(KR_IOREMAP, "query_ioRemap oid=%c sta=%c");
KS_RESPONSE(KR_GPIO_STATUS, "gpio_status oid=%c status=%c");
KS_RESPONSE(KR_FINE_STATUS, "finetuning_status oid=%c flag=%i steps=%u");

#define KS_ZA_MOTORS    4
enum { KS_ZA_RUN = 1, KS_ZA_RISE = 2, KS_ZA_QUICK = 4, KS_ZA_FINE = 8 };        /* the firmware's own bits */

typedef struct KsZaMotor {
    int step_pin, dir_pin, switch_pin;
    uint8_t away, untrig, kept_dir, filter;     /* zd_up, zes_untrig; the direction pin before the run; triggered readings running */
    uint32_t count;                             /* steps of this leg */
} KsZaMotor;

typedef struct KsZa {
    bool up, k2;                        /* a z_align_up oid; the K2's form of the run */
    KsZaMotor m[KS_ZA_MOTORS];
    uint32_t n;                         /* how many config_z_align_add there were */
    uint32_t interval, quick, slow, rising, safe;
    uint32_t at_switch;                 /* a bit a motor: its switch has read triggered filter_need times running */
    uint8_t flags, filter_need, passes, done;   /* done: what the next z_align_status says in flag */
    int32_t delta[KS_ZA_MOTORS];
    uint64_t report;
} KsZa;

typedef struct KsIoRemap {
    int src_pin, pin;
    uint8_t rest, def, filter_need, away;       /* src_pullup, remap_def; readings away from rest, running */
    int8_t out;                                 /* what this drove the copy's pin to last */
    bool on;
    uint32_t period, ticks;
} KsIoRemap;

static void ks_za_stop(KSim *k, KsObj *o);
static void ks_ioremap_stop(KSim *k, KsObj *o);
KS_KIND(KO_ZA, ks_za_stop, NULL, sizeof(KsZa));
KS_KIND(KO_IOREMAP, ks_ioremap_stop, NULL, sizeof(KsIoRemap));
#define ks_za(o)        ((KsZa *)(o)->x)
#define ks_ioremap(o)   ((KsIoRemap *)(o)->x)

/* ---- z_align ---- */

static bool ks_za_triggered(KSim *k, const KsZaMotor *m)
{
    return (k->hw.pin_in(k->hw.opaque, m->switch_pin) > 0) != (m->untrig != 0);
}

static void ks_za_step(KSim *k, KsZaMotor *m)
{
    ks_pin_out(k, m->step_pin, !k->pin_level[m->step_pin & 0xff]);
    m->count++;
    k->steps++;
}

/* every motor's direction pin: away from the switches, towards them, or (kept) as before the run */
enum { KS_ZA_AWAY, KS_ZA_TOWARDS, KS_ZA_KEPT };

static void ks_za_dirs(KSim *k, KsZa *z, int which, bool anew)
{
    uint32_t i;

    for (i = 0; i < z->n; i++) {
        KsZaMotor *m = &z->m[i];

        ks_pin_out(k, m->dir_pin, which == KS_ZA_KEPT ? m->kept_dir : which == KS_ZA_AWAY ? m->away : !m->away);
        if (anew) {
            m->count = 0;
            m->filter = 0;
        }
    }
    if (anew) {
        z->at_switch = 0;
    }
}

static void ks_za_end(KSim *k, KsObj *o, int flag)
{
    KsZa *z = ks_za(o);

    z->flags = 0;
    z->done = flag;
    ks_timer_del(k, &o->tm);
}

/* an approach's step: each motor whose switch is free steps; true: every switch has been triggered long enough */
static bool ks_za_approach(KSim *k, KsZa *z)
{
    uint32_t i;

    for (i = 0; i < z->n; i++) {
        KsZaMotor *m = &z->m[i];

        if (!ks_za_triggered(k, m)) {
            ks_za_step(k, m);
            z->at_switch &= ~(1u << i);
            m->filter = 0;
        } else if (++m->filter >= z->filter_need) {
            z->at_switch |= 1u << i;
        }
    }
    return z->at_switch == (1u << z->n) - 1;
}

/* every switch reached: the quick approach is followed by a rise; a slow one is a measurement */
static void ks_za_reached(KSim *k, KsObj *o, int measurements)
{
    KsZa *z = ks_za(o);
    uint32_t i;

    z->interval = z->slow;
    if (z->flags & KS_ZA_QUICK) {
        z->flags = (z->flags & ~(KS_ZA_RISE | KS_ZA_QUICK)) | KS_ZA_RISE;
        ks_za_dirs(k, z, KS_ZA_AWAY, true);
        for (i = 0; i < z->n; i++) {
            z->delta[i] = 0;
        }
        return;
    }
    for (i = 1; i < z->n; i++) {
        z->delta[i] = (int32_t)(z->m[i].count - z->m[0].count);
        z->m[i].filter = 0;
    }
    if (++z->passes == measurements) {
        ks_za_dirs(k, z, KS_ZA_KEPT, false);
        ks_za_end(k, o, 1);
        return;
    }
    /* (away again, and the approach after that rise counts as a "quick" one - at the slow speed) */
    z->flags |= KS_ZA_RISE | KS_ZA_QUICK;
    ks_za_dirs(k, z, KS_ZA_AWAY, true);
}

static void ks_za_task_hi(KSim *k, KsObj *o)
{
    KsZa *z = ks_za(o);
    uint32_t i;

    if (!(z->flags & KS_ZA_RISE)) {
        if (ks_za_approach(k, z)) {
            ks_za_reached(k, o, 3);
        }
        return;
    }
    /* the rise: over at the first motor, in their order, that has its steps and a free switch */
    for (i = 0; i < z->n; i++) {
        KsZaMotor *m = &z->m[i];

        ks_za_step(k, m);
        if (m->count >= z->rising && !ks_za_triggered(k, m)) {
            z->flags &= ~KS_ZA_RISE;
            ks_za_dirs(k, z, KS_ZA_TOWARDS, true);
            return;
        }
    }
}

static void ks_za_task_k2(KSim *k, KsObj *o)
{
    KsZa *z = ks_za(o);
    uint32_t i, most = 0, least = UINT32_MAX;
    bool more = false;

    if (!(z->flags & KS_ZA_RISE)) {
        bool reached = ks_za_approach(k, z);

        for (i = 0; i < z->n; i++) {
            most = MAX(most, z->m[i].count);
            least = MIN(least, z->m[i].count);
        }
        if (z->n && most - least > z->safe) {
            ks_za_dirs(k, z, KS_ZA_KEPT, false);
            ks_za_end(k, o, 2);
            return;
        }
        if (reached) {
            ks_za_reached(k, o, 2);
        }
        return;
    }
    for (i = 0; i < z->n; i++) {
        ks_za_step(k, &z->m[i]);
        more |= z->m[i].count < z->rising;
    }
    if (more) {
        return;
    }
    for (i = 0; i < z->n; i++) {
        if (ks_za_triggered(k, &z->m[i])) {
            /* (the firmware leaves the direction pins "towards" here, not as they were) */
            ks_za_end(k, o, 2);
            ks_za_dirs(k, z, KS_ZA_TOWARDS, true);
            return;
        }
    }
    z->flags &= ~KS_ZA_RISE;
    ks_za_dirs(k, z, KS_ZA_TOWARDS, true);
}

static void ks_za_task_up(KSim *k, KsObj *o)
{
    KsZa *z = ks_za(o);
    uint32_t i;

    if (!(z->flags & KS_ZA_RISE) || !z->n) {
        return;
    }
    for (i = 0; i < z->n; i++) {
        KsZaMotor *m = &z->m[i];

        ks_za_step(k, m);
        if (ks_za_triggered(k, m) || m->count >= z->rising) {
            ks_za_dirs(k, z, KS_ZA_KEPT, false);
            ks_za_end(k, o, 1);
            return;
        }
    }
}

static void ks_za_say(KSim *k, KsObj *o)
{
    KS_SEND(k, KR_ZA_STATUS, o->oid, ks_za(o)->done, ks_za(o)->delta[1]);
}

/*
 * query_finetuning's step (the K2's firmware): the motors in their order - one that has made maxDist steps ends it
 * with flag 2; one whose switch is free steps; one whose switch has read triggered filterCnt times running ends it
 * with flag 1 and its count of steps.  The direction pins then go back to what they were.
 */
static void ks_za_fine(KSim *k, KsObj *o)
{
    KsZa *z = ks_za(o);
    uint32_t i, steps = 0;
    int flag = 0;

    for (i = 0; i < z->n && !flag; i++) {
        KsZaMotor *m = &z->m[i];

        if (m->count >= z->rising) {
            flag = 2;
        } else if (!ks_za_triggered(k, m)) {
            ks_za_step(k, m);
            m->filter = 0;
        } else if (++m->filter >= z->filter_need) {
            steps = m->count;
            flag = 1;
        }
    }
    if (flag) {
        ks_za_dirs(k, z, KS_ZA_KEPT, false);
        z->flags = 0;
    }
    if (k->now > z->report || flag) {
        z->report = k->now + (uint64_t)(k->freq / 2);
        KS_SEND(k, KR_FINE_STATUS, o->oid, flag, steps);
    }
}

static void ks_za_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsZa *z = ks_za(o);

    if (!(z->flags & KS_ZA_RUN)) {
        if (z->flags & KS_ZA_FINE) {
            ks_za_fine(k, o);
            if (z->flags & KS_ZA_FINE) {
                ks_timer_set(k, tm, tm->t + z->interval);
            }
        }
        return;
    }
    if (z->up) {
        ks_za_task_up(k, o);
    } else if (z->k2) {
        ks_za_task_k2(k, o);
    } else {
        ks_za_task_hi(k, o);
    }
    if (k->now > z->report || z->done) {
        z->report = k->now + (uint64_t)(k->freq / 2);
        ks_za_say(k, o);
        z->done = 0;
    }
    if (z->flags & KS_ZA_RUN) {
        ks_timer_set(k, tm, tm->t + z->interval);
    }
}

static void ks_za_stop(KSim *k, KsObj *o)
{
    ks_za(o)->flags = 0;
}

static void ks_config_z_align(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_ZA);

    if (o) {
        o->tm.fn = ks_za_event;
    }
}

static void ks_config_z_align_up(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_ZA);

    if (o) {
        o->tm.fn = ks_za_event;
        ks_za(o)->up = true;
    }
}

static void ks_config_z_align_add(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ZA);
    KsZa *z;
    KsZaMotor *m;

    if (!o) {
        return;
    }
    if ((uint64_t)a[1] >= KS_ZA_MOTORS) {
        ks_shutdown(k, "The stepper number is more than USR_EXTRAS_Z_ALIGN_STEPPER_NUM");
        return;
    }
    z = ks_za(o);
    m = &z->m[a[1]];
    z->n++;
    m->step_pin = a[2];
    m->dir_pin = a[3];
    m->away = a[4] != 0;
    m->switch_pin = a[5];
    m->untrig = a[6] != 0;
    m->count = 0;
    /* the step pin low, the direction pin as it stands, the switch's pin pulled to its resting level */
    ks_pin_out(k, m->step_pin, 0);
    m->kept_dir = k->pin_level[m->dir_pin & 0xff];
    ks_pin_out(k, m->dir_pin, m->kept_dir);
    k->hw.pin_input(k->hw.opaque, m->switch_pin, m->untrig);
    z->filter_need = 0;
    z->rising = 0;
    z->at_switch = 0;
    z->flags = 0;
    z->interval = 0;
}

/* a run begins: a[] is oid, enable, quickSpeed, slowSpeed, risingDist, filterCnt (and the K2's safeDist) */
static void ks_za_query(KSim *k, const int64_t *a, bool k2)
{
    KsObj *o = ks_obj(k, a[0], KO_ZA);
    KsZa *z;
    uint32_t i;
    bool triggered = false;

    if (!o) {
        return;
    }
    z = ks_za(o);
    ks_timer_del(k, &o->tm);
    if (!(uint32_t)a[2] || !(uint32_t)a[3] || !(uint32_t)a[4]) {
        ks_shutdown(k, z->up ? "query_z_align_up speed and distance are invalid" : "query_z_align speed and distance are invalid");
        return;
    }
    z->k2 = k2;
    z->quick = a[2];
    z->slow = a[3];
    if (a[1] != 1) {
        z->flags = 0;
        ks_za_say(k, o);
        return;
    }
    z->rising = a[4];
    z->filter_need = a[5];
    z->safe = k2 ? (uint32_t)a[6] : 0;
    z->at_switch = 0;
    z->flags |= KS_ZA_RUN;
    for (i = 0; i < z->n; i++) {
        z->m[i].kept_dir = k->pin_level[z->m[i].dir_pin & 0xff];
        triggered |= !z->up && ks_za_triggered(k, &z->m[i]);
    }
    if (z->up) {
        z->flags |= KS_ZA_RISE | KS_ZA_QUICK;
        ks_za_dirs(k, z, KS_ZA_TOWARDS, true);
        z->interval = z->quick;
    } else if (!triggered) {
        z->flags |= KS_ZA_QUICK;
        ks_za_dirs(k, z, KS_ZA_TOWARDS, true);
        z->interval = z->quick;
    } else {
        z->flags |= KS_ZA_RISE | KS_ZA_QUICK;
        ks_za_dirs(k, z, KS_ZA_AWAY, true);
        z->interval = z->slow;
    }
    z->done = 0;
    z->passes = 0;
    z->report = k->now + z->interval + (uint64_t)(k->freq / 2);
    ks_timer_set(k, &o->tm, k->now + z->interval);
    ks_za_say(k, o);
}

static void ks_query_z_align(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_za_query(k, a, false);
}

static void ks_query_z_align_k2(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_za_query(k, a, true);
}

/*
 * query_finetuning oid enable speed maxDist filterCnt (the K2's firmware; Creality's GET_MAX_Z sends it after a G28 to
 * measure how far the bed can go down): towards the switches, an edge on every motor's step pin each `speed` ticks,
 * until a switch has read triggered filterCnt times running - finetuning_status flag 1 with that motor's steps - or a
 * motor has made maxDist steps - flag 2, steps 0.  Answered at once with flag 0, and every half second while it runs.
 * A switch that reads triggered at the start: flag 1, steps 0, and nothing is moved.  enable not 1: stopped, flag 0.
 */
static void ks_query_finetuning(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ZA);
    KsZa *z;
    uint32_t i;
    bool triggered = false;

    if (!o) {
        return;
    }
    z = ks_za(o);
    ks_timer_del(k, &o->tm);
    if (!(uint32_t)a[2] || !(uint32_t)a[3] || !(uint32_t)a[4]) {
        ks_shutdown(k, "query_finetuning speed and distance are invalid");
        return;
    }
    z->flags &= ~KS_ZA_RUN;
    z->slow = a[2];
    if (a[1] != 1) {
        z->flags = 0;
        KS_SEND(k, KR_FINE_STATUS, o->oid, 0, 0);
        return;
    }
    z->rising = a[3];
    z->filter_need = a[4];
    z->flags |= KS_ZA_FINE;
    for (i = 0; i < z->n; i++) {
        triggered |= ks_za_triggered(k, &z->m[i]);
    }
    if (triggered) {
        /* (the firmware starts no timer here: nothing more comes) */
        KS_SEND(k, KR_FINE_STATUS, o->oid, 1, 0);
        return;
    }
    for (i = 0; i < z->n; i++) {
        KsZaMotor *m = &z->m[i];

        m->kept_dir = k->pin_level[m->dir_pin & 0xff];
        ks_pin_out(k, m->dir_pin, !m->away);
        m->count = 0;
    }
    z->interval = z->slow;
    z->report = k->now + z->interval + (uint64_t)(k->freq / 2);
    ks_timer_set(k, &o->tm, k->now + z->interval);
    KS_SEND(k, KR_FINE_STATUS, o->oid, 0, 0);
}

static void ks_z_align_force_stop(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ZA);

    if (o) {
        ks_za_dirs(k, ks_za(o), KS_ZA_KEPT, false);
        ks_za(o)->filter_need = 0;
        ks_za(o)->rising = 0;
        ks_za(o)->safe = 0;
        ks_za(o)->interval = 0;
        ks_za(o)->at_switch = 0;
        ks_za(o)->flags = 0;
        ks_timer_del(k, &o->tm);
    }
}

/* ---- ioRemap ---- */

static void ks_ioremap_out(KSim *k, KsIoRemap *r, int level)
{
    r->out = level;
    ks_pin_out(k, r->pin, level);
}

static void ks_ioremap_stop(KSim *k, KsObj *o)
{
    ks_ioremap(o)->on = false;
    ks_ioremap_out(k, ks_ioremap(o), ks_ioremap(o)->def);
    ks_ioremap(o)->away = 0;
}

static void ks_ioremap_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsIoRemap *r = ks_ioremap(o);
    int level = k->hw.pin_in(k->hw.opaque, r->src_pin) > 0;

    if (!r->on) {
        return;
    }
    /* (the firmware writes the pin at every reading; here only when its level changes) */
    if (level == r->rest) {
        if (r->out != r->def) {
            ks_ioremap_out(k, r, r->def);
        }
        r->away = 0;
    } else if (r->away++ >= r->filter_need && r->out != !r->def) {
        ks_ioremap_out(k, r, !r->def);
    }
    if (r->ticks > 49999) {
        r->ticks = 0;
        KS_SEND(k, KR_IOREMAP, o->oid, level);
    } else {
        r->ticks++;
    }
    ks_timer_set(k, tm, tm->t + r->period);
}

static void ks_config_ioremap(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_IOREMAP);
    KsIoRemap *r;

    if (!o) {
        return;
    }
    r = ks_ioremap(o);
    r->src_pin = a[1];
    r->rest = a[2] != 0;
    r->pin = a[3];
    r->def = a[4] != 0;
    r->filter_need = 5;
    r->period = 1200;
    k->hw.pin_input(k->hw.opaque, r->src_pin, r->rest);
    ks_ioremap_out(k, r, r->def);
    o->tm.fn = ks_ioremap_event;
}

static void ks_operation_ioremap(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_IOREMAP);
    KsIoRemap *r;

    if (!o) {
        return;
    }
    r = ks_ioremap(o);
    ks_timer_del(k, &o->tm);
    r->away = 0;
    if (a[1] == 1) {
        if (a[2]) {
            r->filter_need = a[2];
        }
        if (a[3]) {
            r->period = a[3];
        }
        r->on = true;
        r->out = -1;                    /* (the pin is the probe's too: whatever it is now, the first reading sets it) */
        ks_timer_set(k, &o->tm, k->now + r->period);
    } else {
        r->on = false;
        ks_ioremap_out(k, r, r->def);
    }
    KS_SEND(k, KR_IOREMAP, o->oid, r->rest);
}

/* ---- query_gpio_status ---- */

static void ks_query_gpio_status(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_SEND(k, KR_GPIO_STATUS, a[0], k->pin_level[a[1] & 0xff]);
}

static KsRsp *const ks_zalign_rsps[] = { KR_ZA_STATUS, KR_IOREMAP, KR_GPIO_STATUS, KR_FINE_STATUS, NULL };

#define KS_ZA_ADD   "oid=%c z_indx=%c zs_pin=%c zd_pin=%c zd_up=%c zes_pin=%c zes_untrig=%c"
#define KS_ZA_QUERY "oid=%c enable=%c quickSpeed=%u slowSpeed=%u risingDist=%u filterCnt=%c"

static const KsCmd ks_zalign_cmds[] = {
    { "config_z_align oid=%c", ks_config_z_align },
    { "config_z_align_add " KS_ZA_ADD, ks_config_z_align_add },
    { "query_z_align " KS_ZA_QUERY, ks_query_z_align },
    { "query_z_align " KS_ZA_QUERY " safeDist=%u", ks_query_z_align_k2 },
    { "z_align_force_stop oid=%c", ks_z_align_force_stop },
    { "query_finetuning oid=%c enable=%c speed=%u maxDist=%u filterCnt=%c", ks_query_finetuning },
    { "config_z_align_up oid=%c", ks_config_z_align_up },
    { "config_z_align_up_add " KS_ZA_ADD, ks_config_z_align_add },
    { "query_z_align_up " KS_ZA_QUERY, ks_query_z_align },
    { "config_ioRemap oid=%c src_pin=%c src_pullup=%c remap_pin=%c remap_def=%c", ks_config_ioremap },
    { "operation_ioRemap oid=%c operation=%c filterNum=%c periodTicks=%u", ks_operation_ioremap },
    { "query_gpio_status oid=%c gpio_pin=%c", ks_query_gpio_status },
    { NULL }
};

KSIM_REGISTER(zalign, ks_zalign_cmds, ks_zalign_rsps, NULL);
