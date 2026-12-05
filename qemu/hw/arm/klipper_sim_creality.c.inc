/*
 * Creality's fan check, for a simulated chip (klipper_sim.c.inc).
 *
 * Asked (query_fancheck, which fans: a bit each), the firmware looks at those fans' speed
 * signals 120 times, 1/3200 s apart, and says each one's speed: from the mean length of the
 * signal's high stretches, 48000 over that many looks, in turns a minute - a fan at 4800 turns
 * a minute, whose signal is high for ten looks, reads 4800; a signal that does not change reads 0.
 *
 * Modelled from what Creality's firmware does on the line; nothing of it copied.  Their
 * nozzle-pressure probe is a family of its own (klipper_sim_prtouch.c.inc).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/* the response this family sends, as the firmware's dictionary has it */
KS_RESPONSE(KR_FAN_STATUS, "fan_status oid=%c fan0_speed=%u fan1_speed=%u fan2_speed=%u fan3_speed=%u fan4_speed=%u");

/* what the family keeps of its oid */
typedef struct KsFan {
    int n, pin[5];
    uint8_t which, sample[5][120];
    int at;
} KsFan;

KS_KIND(KO_FANCHECK, NULL, NULL, sizeof(KsFan));
#define ks_fan(o)   ((KsFan *)(o)->x)

#define KS_FAN_LOOKS    120

static void ks_fancheck_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    int64_t v[6] = { o->oid };
    int f, i;

    if (ks_fan(o)->at < KS_FAN_LOOKS) {
        for (f = 0; f < 5; f++) {
            ks_fan(o)->sample[f][ks_fan(o)->at] = (ks_fan(o)->which >> f & 1) && f < ks_fan(o)->n && k->hw.pin_in(k->hw.opaque, ks_fan(o)->pin[f]);
        }
        ks_fan(o)->at++;
        ks_timer_set(k, tm, tm->t + (uint64_t)(k->freq / 3200));
        return;
    }
    for (f = 0; f < 5; f++) {
        const uint8_t *s = ks_fan(o)->sample[f];
        int first = -1, last = -1, high = 0, runs = 0;

        /* whole high stretches only: from the first change to the last */
        for (i = 1; i < KS_FAN_LOOKS; i++) {
            if (s[i] != s[i - 1]) {
                if (first < 0) {
                    first = i;
                }
                last = i;
            }
        }
        for (i = first; first >= 0 && i < last; i++) {
            high += s[i];
            runs += s[i] && (i == first || !s[i - 1]);
        }
        v[1 + f] = runs && high ? 48000 * runs / high : 0;
    }
    ks_send(k, KR_FAN_STATUS, v, NULL, 0);
    ks_fan(o)->at = 0;
    ks_fan(o)->which = 0;
}

static void ks_config_fancheck(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_FANCHECK);
    int i;

    if (!o) {
        return;
    }
    if (a[1] > 5) {
        ks_shutdown(k, "The fan number is more than USR_EXTRAS_FAN_MAX");
        return;
    }
    o->tm.fn = ks_fancheck_event;
    ks_fan(o)->n = a[1];
    for (i = 0; i < ks_fan(o)->n; i++) {
        ks_fan(o)->pin[i] = a[2 + 2 * i];
        k->hw.pin_input(k->hw.opaque, ks_fan(o)->pin[i], !!a[3 + 2 * i]);
    }
}

static void ks_query_fancheck(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_FANCHECK);

    if (!o) {
        return;
    }
    if (!a[1] || (a[1] & ~0x1f)) {
        ks_shutdown(k, "args[1] is invalid");
        return;
    }
    ks_fan(o)->which = a[1];
    ks_fan(o)->at = 0;
    ks_timer_set(k, &o->tm, k->now + ks_us(k, 500));
}

/* ---- what this family registers ---- */

static KsRsp *const ks_creality_rsps[] = {
    KR_FAN_STATUS,
    NULL
};

static const KsCmd ks_creality_cmds[] = {
    { "config_fancheck oid=%c fan_num=%c fan0_pin=%c pull_up0=%c fan1_pin=%c pull_up1=%c fan2_pin=%c pull_up2=%c fan3_pin=%c pull_up3=%c fan4_pin=%c pull_up4=%c", ks_config_fancheck },
    { "query_fancheck oid=%c which_fan=%c", ks_query_fancheck },
    { NULL }
};

KSIM_REGISTER(creality, ks_creality_cmds, ks_creality_rsps, NULL);
