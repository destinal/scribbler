/*
 * Creality's "prtouch_apax": the nozzle's pressure sensor streamed to Klipper together with the
 * extruder's speed (the K2 family's PRES_CHECK reads it while the nozzle is wiped; the Hi
 * configures it and does not start it).  For the simulated chip (klipper_sim.c.inc); part of the
 * Hi's generation of the probe code (klipper_sim_prtouch3.c.inc has its gauge and its packing).
 *
 * Its source is not published: Creality's Klipper releases (github.com/CrealityOfficial/
 * K2_Series_Klipper and Hi_Klipper) have the probe's firmware compiled (src/prtouch_v3.o, an
 * ARM object file with its names and debug information) beside a stub that declares the
 * commands and the version, 71 (src/prtouch_v3_compile.c), and Klipper's side compiled too
 * (klippy/extras/prtouch_v3_wrapper.cpython-39.so).  Written from the compiled firmware read
 * as data (the K2's noz0_110_G30 1.1.0.48: the three handlers and the main loop's part that
 * sends), from the emulated chip's recorded stream, and from what Creality's Klipper sends
 * (the command formats only).  The published object was not compared with the model.  No
 * code of theirs is in here.
 *
 *   config_prtouch_apax oid oid_estp    kept: oid is the pressure probe's own oid (no oid is
 *       made), oid_estp the extruder's stepper.  No answer.
 *   start_prtouch_apax oid cfg_regs acq_tick    the gauges' state and the packed lists are
 *       emptied, sampling begins; answered ack_prtouch (expar1: acq_tick).
 *   stop_prtouch_apax oid               sampling ends; answered ack_prtouch (all 0).
 * While it samples, every reading of the gauge (as the probe reads it: the CS1237's handshake
 * first, then a reading for every conversion, 1280 a second) adds three values to three packed
 * lists: the chip's clock, the reading as it came (no filter), and the extruder stepper's step
 * interval of that moment in ticks - negative when its direction for coming moves is set, 0 when
 * it has no move.  When the three lists together come to more than 41 bytes they are sent as
 * resault_prtouch_apax (ch: the gauge, len: how many readings) and begun anew: six readings a
 * message at rest, some 200 messages a second.
 *
 * Not modelled: the on-chip converter form (the gauge's clock and data pin the same: readings
 * every acq_tick), which none of these printers configures.  A choice of this model: the stream
 * ends at a shutdown.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_APAX, "resault_prtouch_apax oid=%c ch=%c len=%c ticks=%.*s datas=%.*s espds=%.*s");

typedef struct KsApax {
    int oid, estp;                      /* config_prtouch_apax's: the probe's oid (-1: not configured), the extruder's stepper */
    uint32_t acq;                       /* 0: not sampling */
    uint8_t cfg;
    KsPack t[4], d[4], e[4];
    KsTimer tm;
} KsApax;

static KsFamily ks_family_apax;
#define ks_apax(k)      ((KsApax *)KS_STATE(k, apax))

/* the response's three strings of bytes, each in its place: v[] holds 0, 1, 2 there */
static void ks_apax_send(KSim *k, const int64_t *v, const uint8_t *const s[3], const int len[3])
{
    const KsRspSlot *r = ks_rsp_slot(k, KR_APAX);
    uint8_t m[KS_BLOCK_MAX + 16];
    int n, i;

    if (!r->have) {
        ks_send(k, KR_APAX, v, NULL, 0);        /* (says so and stops) */
        return;
    }
    n = ks_put_vlq(m, r->id);
    for (i = 0; i < r->nargs; i++) {
        if (r->type[i] == 's') {
            int which = r->from[i] >= 0 ? (int)v[r->from[i]] : 0, l = len[which];

            if (n + 1 + l > KS_BLOCK_MAX - 5) {
                l = MAX(KS_BLOCK_MAX - 5 - n - 1, 0);
            }
            m[n++] = l;
            memcpy(m + n, s[which], l);
            n += l;
        } else {
            n += ks_put_vlq(m + n, r->from[i] >= 0 ? v[r->from[i]] : 0);
        }
    }
    ks_send_block(k, m, n);
}

/* the extruder's speed as the firmware puts it: its stepper's interval, signed by the direction set for coming moves; 0: no move */
static int32_t ks_apax_espd(KSim *k, int oid)
{
    const KsObj *o = oid >= 0 && oid < k->noid ? k->oid[oid] : NULL;

    if (!o || o->kind != KO_STEPPER || !o->u.st.left) {
        return 0;
    }
    return o->u.st.next_dir ? -(int32_t)o->u.st.interval : (int32_t)o->u.st.interval;
}

static struct KsPr3 *ks_apax_probe(KSim *k)
{
    KsApax *x = ks_apax(k);
    KsObj *o = x->oid >= 0 && x->oid < k->noid ? k->oid[x->oid] : NULL;

    return o && o->kind == KO_PRES3 && ks_pr3(o)->by_pins ? ks_pr3(o) : NULL;
}

static void ks_apax_event(KSim *k, KsTimer *tm)
{
    KsApax *x = ks_apax(k);
    struct KsPr3 *p = ks_apax_probe(k);
    int c;

    if (!x->acq || !p) {
        return;
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, KS_PR3_LOOK_US));
    for (c = 0; c < p->nch; c++) {
        int32_t v;

        if (!ks_pr3_look(k, p, c, x->cfg, &v)) {
            continue;
        }
        ks_pack_add(&x->t[c], (int32_t)(uint32_t)k->now);
        ks_pack_add(&x->d[c], v);
        ks_pack_add(&x->e[c], ks_apax_espd(k, x->estp));
        if (x->t[c].size + x->d[c].size + x->e[c].size > 41) {
            uint8_t t[KS_PR3_LEN * 5 + 20], d[KS_PR3_LEN * 5 + 20], e[KS_PR3_LEN * 5 + 20];
            const uint8_t *const s[3] = { t, d, e };
            const int len[3] = { ks_pack_out(&x->t[c], t), ks_pack_out(&x->d[c], d), ks_pack_out(&x->e[c], e) };

            ks_apax_send(k, (const int64_t[]){ x->oid, c, x->t[c].n, 0, 1, 2 }, s, len);
            memset(&x->t[c], 0, sizeof(x->t[c]));
            memset(&x->d[c], 0, sizeof(x->d[c]));
            memset(&x->e[c], 0, sizeof(x->e[c]));
        }
    }
}

static void ks_config_prtouch_apax(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_apax(k)->oid = a[0];
    ks_apax(k)->estp = a[1];
}

static void ks_start_prtouch_apax(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsApax *x = ks_apax(k);
    struct KsPr3 *p = ks_apax_probe(k);
    int c;

    memset(x->t, 0, sizeof(x->t));
    memset(x->d, 0, sizeof(x->d));
    memset(x->e, 0, sizeof(x->e));
    for (c = 0; p && c < 4; c++) {
        ks_pr3_clear(p, c);
    }
    x->cfg = a[1];
    x->acq = a[2];
    ks_timer_del(k, &x->tm);
    if (x->acq) {
        ks_timer_set(k, &x->tm, k->now + ks_us(k, KS_PR3_LOOK_US));
    }
    /* (answered under the oid of config_prtouch_apax, whatever this command's says) */
    ks_pr3_ack(k, x->oid, 0, a[2]);
}

static void ks_stop_prtouch_apax(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsApax *x = ks_apax(k);

    x->acq = 0;
    ks_timer_del(k, &x->tm);
    ks_pr3_ack(k, x->oid, 0, 0);
}

static void ks_apax_start(KSim *k)
{
    KsApax *x = ks_apax(k);

    memset(x, 0, sizeof(*x));           /* (the engine has emptied its timers) */
    x->tm.fn = ks_apax_event;
}

static void ks_apax_shutdown(KSim *k)
{
    ks_apax(k)->acq = 0;
    ks_timer_del(k, &ks_apax(k)->tm);
}

static KsRsp *const ks_apax_rsps[] = { KR_APAX, NULL };

static const KsCmd ks_apax_cmds[] = {
    { "config_prtouch_apax oid=%c oid_estp=%c", ks_config_prtouch_apax },
    { "start_prtouch_apax oid=%c cfg_regs=%c acq_tick=%u", ks_start_prtouch_apax },
    { "stop_prtouch_apax oid=%c", ks_stop_prtouch_apax },
    { NULL }
};

KSIM_REGISTER(apax, ks_apax_cmds, ks_apax_rsps, NULL, .state_size = sizeof(KsApax), .start = ks_apax_start, .shutdown = ks_apax_shutdown);
