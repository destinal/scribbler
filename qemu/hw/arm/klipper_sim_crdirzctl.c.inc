/*
 * Creality's own "dirzctl" (klippy/extras/dirzctl.py of its Nebula firmware), for a simulated chip
 * (klipper_sim_families.c.inc includes this): the mainboard's chip steps the Z motors by itself, a
 * count of pulses at a steady rate.  The Ender-5 Max (F004) configures it on its mainboard
 * ([dirzctl] use_mcu: mcu); its own probing (prtouch_v2) never runs it, only the G-code DIRZCTL and
 * the older prtouch module do.
 *
 *   config_dirzctl oid z_count                         the Z motors, 1 to 4
 *   add_dirzctl oid index dir_pin step_pin dir_invert step_invert
 *                                                      one motor: its pins, as Klipper's stepper has them
 *   run_dirzctl oid direct step_us step_cnt            step_cnt pulses, one every step_us, direct 1 or 0
 *   result_dirzctl oid step tick                       the pulses still to make and the chip's clock
 *
 * As the emulated chip with Creality's own program (mcu0_001_G32 build 005) did, on its lines and
 * its pins (no code of the firmware was read):
 *   - the direction pins are set to direct ^ dir_invert, and left so after the run;
 *   - the first pulse is made at once and result_dirzctl says step=step_cnt-1 with the clock; then
 *     a pulse every step_us; after the last, result_dirzctl step=0 with the clock (100 pulses at
 *     1500 us: 0.149 s between the two answers; one count is one whole pulse, two edges);
 *   - a run_dirzctl with step_cnt above 0 while a run is going on: the chip made no more pulse,
 *     sent nothing more and stopped answering (Klipper: "Lost communication with MCU").  Here the
 *     simulated chip shuts down and says so, rather than going silent.
 * Not seen, so chosen: run_dirzctl with step_cnt 0 during a run stops it and answers with the
 * pulses still to make (Klipper's prtouch reads the two answers' difference as the steps made);
 * with no run going on it does nothing.  The steps do not change Klipper's stepper position in
 * the chip (Klipper sets the position anew afterwards), as on the real one.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_CR_DIRZCTL, "result_dirzctl oid=%c step=%u tick=%u");

#define KS_DZ_MAX   4

typedef struct KsCrDz {             /* Creality's dirzctl: Z stepped by the chip */
    int n, dir[KS_DZ_MAX], step[KS_DZ_MAX], dir_inv[KS_DZ_MAX], step_inv[KS_DZ_MAX];
    bool run;
    uint32_t left;                  /* pulses still to make */
    uint32_t step_us;
} KsCrDz;

static void ks_crdz_stop(KSim *k, KsObj *o);

KS_KIND(KO_CRDZ, ks_crdz_stop, NULL, sizeof(KsCrDz));
#define ks_crdz(o)  ((KsCrDz *)(o)->x)

static void ks_crdz_stop(KSim *k, KsObj *o)
{
    ks_crdz(o)->run = false;
}

/* one whole pulse on every motor's step pin */
static void ks_crdz_pulse(KSim *k, KsObj *o)
{
    KsCrDz *d = ks_crdz(o);
    int i;

    for (i = 0; i < d->n; i++) {
        ks_pin_out(k, d->step[i], !d->step_inv[i]);
        ks_pin_out(k, d->step[i], d->step_inv[i]);
    }
    k->steps++;
    d->left--;
}

static void ks_crdz_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsCrDz *d = ks_crdz(o);

    if (!d->run) {
        return;
    }
    ks_crdz_pulse(k, o);
    if (!d->left) {
        d->run = false;
        KS_SEND(k, KR_CR_DIRZCTL, o->oid, 0, (uint32_t)k->now);
        return;
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, d->step_us));
}

static void ks_cr_config_dirzctl(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_CRDZ);

    if (o) {
        o->tm.fn = ks_crdz_event;
        ks_crdz(o)->n = a[1] > 0 && a[1] <= KS_DZ_MAX ? a[1] : 0;
    }
}

static void ks_cr_add_dirzctl(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_CRDZ);
    KsCrDz *d;

    if (!o || a[1] < 0 || a[1] >= ks_crdz(o)->n) {
        return;
    }
    d = ks_crdz(o);
    d->dir[a[1]] = a[2];
    d->step[a[1]] = a[3];
    d->dir_inv[a[1]] = !!a[4];
    d->step_inv[a[1]] = !!a[5];
}

static void ks_cr_run_dirzctl(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_CRDZ);
    KsCrDz *d;
    int i;

    if (!o) {
        return;
    }
    d = ks_crdz(o);
    if (a[3] == 0) {
        if (d->run) {
            d->run = false;
            ks_timer_del(k, &o->tm);
            KS_SEND(k, KR_CR_DIRZCTL, o->oid, d->left, (uint32_t)k->now);
        }
        return;
    }
    if (d->run) {
        ks_shutdown(k, "run_dirzctl during a run: Creality's chip stops answering then");
        return;
    }
    if (!d->n) {
        return;
    }
    for (i = 0; i < d->n; i++) {
        ks_pin_out(k, d->dir[i], !!a[1] ^ d->dir_inv[i]);
    }
    d->run = true;
    d->left = a[3];
    d->step_us = a[2] ? a[2] : 1;
    ks_crdz_pulse(k, o);
    KS_SEND(k, KR_CR_DIRZCTL, o->oid, d->left, (uint32_t)k->now);
    if (!d->left) {
        d->run = false;
        KS_SEND(k, KR_CR_DIRZCTL, o->oid, 0, (uint32_t)k->now);
        return;
    }
    ks_timer_set(k, &o->tm, k->now + ks_us(k, d->step_us));
}

/* ---- what this family registers ---- */

static KsRsp *const ks_crdirzctl_rsps[] = {
    KR_CR_DIRZCTL,
    NULL
};

static const KsCmd ks_crdirzctl_cmds[] = {
    { "config_dirzctl oid=%c z_count=%c", ks_cr_config_dirzctl },
    { "add_dirzctl oid=%c index=%c dir_pin=%u step_pin=%u dir_invert=%c step_invert=%c", ks_cr_add_dirzctl },
    { "run_dirzctl oid=%c direct=%c step_us=%u step_cnt=%u", ks_cr_run_dirzctl },
    { NULL }
};

KSIM_REGISTER(crdirzctl, ks_crdirzctl_cmds, ks_crdirzctl_rsps, NULL);
