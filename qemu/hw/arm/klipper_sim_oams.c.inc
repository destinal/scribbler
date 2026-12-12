/*
 * The OpenAMS unit protocol (contract C1) as a Cortex Bridge speaks it for each Bambu Lab AMS
 * behind it: one simulated chip per AMS (cortex_bridge.c.inc makes them), whose dictionary is
 * our own, made here (ks_oams_dictionary()) - there is no firmware file to read one from.
 *
 * Written from OpenAMS's MIT-licensed contract (docs/contracts/C1_firmware_host.md) and the
 * format strings its host driver looks up (src/oams.py, src/ams_family.py); no code of theirs is
 * in here, and none of the bridge's own firmware was read.
 *
 * NOT a real bridge's dictionary: which constants and commands a Cortex Bridge publishes, its
 * CLOCK_FREQ, MCU and version strings, HOST_WATCHDOG_MS and the AMS_REASON_* numbers are taken
 * from C1 and the host's lookups, and the numbers C1 does not give are chosen (marked so below).
 *
 * What is modelled (stage 2 of the OpenAMS plan: the command table, no filament physics):
 *   - the session: armed at finalize_config, any inbound command keeps the host watchdog fed; it
 *     fires after HOST_WATCHDOG_MS without one: the pending operation ends SESSION_LOST, the
 *     unit latches host_communication_lost and shuts down (only FIRMWARE_RESTART, or the
 *     bridge's config_reset and a new configuration, recovers it);
 *   - admission (configured, watchdog armed, not shut down, the AMS reachable), and exactly one
 *     terminal status per accepted generation, after motion stopped; busy and refusals at once;
 *   - load, calibration and unload with the odometer turning at the feed's speed (no buffer and
 *     no path yet: a load ends when the host confirms arrival, or with FEED_OVERRUN at the
 *     bridge's limit, ptfe length + 200 mm); the follower's requests;
 *   - telemetry (stats several times a second, the current once a second, the polled board,
 *     domain, dryer and environment statuses), identity, link status;
 *   - tags as the AMS's decoded summary (ams_tray_info), reads (2 s), the stored setting of a
 *     bay (ams_set_tray_info, its two results); dryer start/stop as a timed state machine
 *     without heat; the fault clear.
 * The bays (spools, tags) come from the person at the printer (ks_oams_bay()).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/* ---- C1's numbers ---- */

enum { OAMS_ST_LOADING = 0, OAMS_ST_UNLOADING = 1, OAMS_ST_FORWARD = 2, OAMS_ST_REVERSE = 3, OAMS_ST_COASTING = 4,
       OAMS_ST_STOPPED = 5, OAMS_ST_CALIBRATING = 6, OAMS_ST_ERROR = 7 };
enum { OAMS_OK = 0, OAMS_ERR = 1, OAMS_BUSY = 2, OAMS_ALREADY = 3, OAMS_NO_SPOOL = 4, OAMS_KLIPPER_CALL = 5, OAMS_CANCELLED = 6,
       OAMS_TIMEOUT = 7, OAMS_UNCALIBRATED = 8, OAMS_SESSION_LOST = 9 };
/* the reasons of a failed operation (AMS_REASON_*): the names are C1's, the numbers chosen */
enum { OAMS_R_NONE = 0, OAMS_R_FEED_OVERRUN, OAMS_R_FEED_STALLED, OAMS_R_ARRIVAL_ACK_TIMEOUT, OAMS_R_MOVING_NOT_OBSERVED,
       OAMS_R_RETRACT_TIMEOUT, OAMS_R_FOLLOW_NOT_CONFIRMED, OAMS_R_STOP_NOT_CONFIRMED, OAMS_R_FEED_DISTANCE_TIMEOUT,
       OAMS_R_ODOMETER_LOST, OAMS_R_NO_SPOOL, OAMS_R_HOST_SESSION_LOST, OAMS_R_UNIT_SILENT, OAMS_R_ERROR_BASE = 100 };
/* motion states and stages, dryer states, faults (C1 section 3) */
enum { OAMS_M_IDLE = 0, OAMS_M_LOAD, OAMS_M_FOLLOW, OAMS_M_UNLOAD, OAMS_M_FAULT, OAMS_M_POSITIONING };
enum { OAMS_STAGE_STOPPED = 0, OAMS_STAGE_FEED_TO_HUB = 1, OAMS_STAGE_TO_BUFFER = 3, OAMS_STAGE_FOLLOW = 4, OAMS_STAGE_UNLOAD_TO_HUB = 5 };
enum { OAMS_D_OFF = 0, OAMS_D_PREHEAT, OAMS_D_HOLD, OAMS_D_TIMED, OAMS_D_COOLDOWN, OAMS_D_FAULT };
enum { OAMS_F_NONE = 0, OAMS_F_HEATER_OVERTEMP = 3, OAMS_F_FAN_STALLED = 7, OAMS_F_HOST_LOST = 17, OAMS_F_LANE_OBSTRUCTED = 25 };
enum { OAMS_REQ_OK = 0, OAMS_REQ_BUSY, OAMS_REQ_BAD_BAY, OAMS_REQ_BAD_PARAM, OAMS_REQ_FAULTED, OAMS_REQ_UNAVAILABLE };
/* ams_tray_info states */
enum { OAMS_T_EMPTY = 0, OAMS_T_PRESENT, OAMS_T_READING, OAMS_T_NO_TAG, OAMS_T_DECODED, OAMS_T_FAILED };

/* the models: what AMS_FAMILY names */
enum { OAMS_AMS1 = 1, OAMS_AMS2, OAMS_HT };

#define OAMS_CLOCK_FREQ         12000000        /* chosen: no bridge's dictionary was seen */
#define OAMS_WATCHDOG_MS        5000            /* chosen: C1 asks for 2000 at least */
#define OAMS_CLICKS_PER_MM      1.14            /* the odometer (OpenAMS's guide) */
#define OAMS_FEED_MM_S          250.0           /* chosen: full speed */
#define OAMS_RETRACT_MM_S       250.0           /* chosen */
#define OAMS_OVERRUN_MM         200.0           /* C1 4.3.1: past the limit by this much without the arrival */
#define OAMS_CAL_DEFAULT_CLICKS 4560            /* chosen: 4 m */
#define OAMS_CAL_MAX_CLICKS     11400           /* chosen: 10 m */
#define OAMS_TICK_US            100000          /* the unit's own loop, 10 a second */
#define OAMS_READ_TICKS         20              /* a tag read: 2 s (chosen) */
#define OAMS_WRITE_TICKS        2               /* a stored setting written: 0.2 s (chosen) */

/* ---- the responses ---- */

KS_RESPONSE(KR_OAMS_STATUS, "oams_action_status action=%c code=%c value=%u");
KS_RESPONSE(KR_OAMS_STATUS2, "oams_action_status2 action=%c code=%c value=%u gen=%c");
KS_RESPONSE(KR_OAMS_STATS, "oams_cmd_stats fps_value=%u hub_hes_value_0=%c hub_hes_value_1=%c hub_hes_value_2=%c hub_hes_value_3=%c "
                           "f1s_hes_value_0=%c f1s_hes_value_1=%c f1s_hes_value_2=%c f1s_hes_value_3=%c encoder_clicks=%u");
KS_RESPONSE(KR_OAMS_CURRENT, "oams_cmd_current_status current_value=%u");
KS_RESPONSE(KR_OAMS_SPOOL, "oams_query_response_spool spool=%u");
KS_RESPONSE(KR_OAMS_BOARD, "ams_ht_board_sensor_status f1s_counts=%hu filament_present=%c hub_counts=%hu hub_filament_present=%c "
                           "door_counts=%hu door_closed=%c encoder_clicks=%i buffer_permille=%i f1s_overcurrent_level=%c "
                           "f1s_overcurrent_active=%c f1s_overcurrent_trips=%u buffer_valid=%c");
KS_RESPONSE(KR_OAMS_DOMAIN, "ams_ht_domain_status motion_state=%c motion_stage=%c motion_fault=%c dryer_state=%c dryer_fault=%c "
                            "system_fault=%c");
KS_RESPONSE(KR_OAMS_DRYER, "ams_ht_dryer_status state=%c fault=%c target_centic=%hu heater_centic=%hi chamber_centic=%hi "
                           "humidity_mgm3=%u remaining_s=%u heater_permille=%hu fan_permille=%hu fan_rpm=%u fan_pwm_permille=%hu "
                           "vent_position=%c purging=%c door_closed=%c");
KS_RESPONSE(KR_OAMS_DRYER_RESULT, "ams_ht_dryer_result result=%c");
KS_RESPONSE(KR_OAMS_ENV, "ams_environment rh_centipercent=%hu temperature_centic=%hi valid=%c");
KS_RESPONSE(KR_OAMS_IDENTITY, "ams_identity uid0=%u uid1=%u uid2=%u");
KS_RESPONSE(KR_OAMS_LINK, "ams_link_status reachable=%c");
KS_RESPONSE(KR_OAMS_TRAY, "ams_tray_info bay=%c state=%c code=%.*s material=%.*s color_rgba=%u nozzle_min_c=%hu nozzle_max_c=%hu");
KS_RESPONSE(KR_OAMS_TRAY_READ, "ams_tray_read_result bay=%c result=%c");
KS_RESPONSE(KR_OAMS_TRAY_WRITE, "ams_tray_write_result bay=%c result=%c");

static KsRsp *const ks_oams_rsps[] = {
    KR_OAMS_STATUS, KR_OAMS_STATUS2, KR_OAMS_STATS, KR_OAMS_CURRENT, KR_OAMS_SPOOL, KR_OAMS_BOARD, KR_OAMS_DOMAIN, KR_OAMS_DRYER,
    KR_OAMS_DRYER_RESULT, KR_OAMS_ENV, KR_OAMS_IDENTITY, KR_OAMS_LINK, KR_OAMS_TRAY, KR_OAMS_TRAY_READ, KR_OAMS_TRAY_WRITE, NULL
};

/* ---- what the unit keeps ---- */

typedef struct KsOamsTag {
    char code[8], material[12];
    uint32_t rgba;
    uint16_t nozzle_min, nozzle_max;
} KsOamsTag;

typedef struct KsOamsBay {
    bool present;                       /* filament at the bay's inlet sensor (f1s) */
    int tag;                            /* the spool's tag: 0 none, 1 a Bambu tag, 2 one that can't be read */
    KsOamsTag spool;                    /* what a Bambu tag says */
    int percent;                        /* left on the spool (our view only: the AMS tells the host nothing of it) */
    int state;                          /* what ams_tray_info says (OAMS_T_*) */
    bool stored;                        /* the bay's stored setting (ams_set_tray_info), for a spool without a tag */
    KsOamsTag setting;
    int reading;                        /* ticks left of a tag read */
    int writing;                        /* ticks left of a write of the setting; its result follows */
} KsOamsBay;

typedef struct KsOams {
    int model, bays;                    /* 0: not an AMS (another family's chip) */
    uint32_t watchdog_ms;
    KsTimer tick;
    uint32_t ticks;
    /* the session */
    bool armed, lost;
    uint64_t heard, commands_seen;      /* when a command came last; the engine's count then */
    /* the operation in flight: one at a time */
    bool op;                            /* one is in flight: */
    int action;                         /* OAMS_ST_LOADING, _UNLOADING or _CALIBRATING */
    int op_bay, op_gen;                 /* op_gen -1: a command without a generation */
    double fed;                         /* clicks fed since its start (an unload: left to pull back) */
    double limit;                       /* clicks: past this without the arrival, the bridge's overrun */
    bool arrived, rewinding;
    int result, value;                  /* a failed or calibrating op's outcome, sent once rewound */
    uint32_t ptfe;                      /* config_oams_ptfe: clicks */
    int loaded;                         /* the bay whose filament is out to the head, -1 none */
    double out_clicks;                  /* how far it is out */
    bool follower;
    uint32_t encoder;
    float fps;                          /* the relayed buffer (0..1): the bridge's, set from outside */
    /* faults, latched per category */
    int motion_fault, dryer_fault, system_fault;
    bool reachable;
    uint8_t identity[12];
    KsOamsBay bay[4];
    /* the dryer (no heat yet: its state and time only) */
    int dryer_state;
    uint16_t dryer_target;
    uint32_t dryer_left_s;
    bool dryer_hold;
    /* the room's air around it */
    uint16_t rh_centipercent;
    int16_t temp_centic;
    bool door_closed;
} KsOams;

static KsFamily ks_family_oams;
#define KS_OAMS(k)  ((KsOams *)KS_STATE(k, oams))

static bool ks_oams_is(KSim *k)
{
    return KS_OAMS(k) && KS_OAMS(k)->model;
}

static uint32_t ks_oams_float(float f)
{
    uint32_t u;

    memcpy(&u, &f, 4);
    return u;
}

static bool ks_oams_dryer(const KsOams *s)
{
    return s->model == OAMS_AMS2 || s->model == OAMS_HT;
}

/* ---- the session ---- */

/* the watchdog armed once the session is configured; what came since is heard */
static void ks_oams_sync(KSim *k)
{
    KsOams *s = KS_OAMS(k);

    if (k->commands != s->commands_seen) {
        s->commands_seen = k->commands;
        s->heard = k->now;
    }
    if (k->configured && !k->shutdown && !s->armed && !s->lost) {
        s->armed = true;
        s->heard = k->now;
        if (s->system_fault == OAMS_F_HOST_LOST) {
            s->system_fault = OAMS_F_NONE;      /* (cleared by the reconnection alone) */
        }
    }
}

/* may an actuating command be taken? */
static bool ks_oams_admitted(KSim *k)
{
    KsOams *s = KS_OAMS(k);

    ks_oams_sync(k);
    return k->configured && s->armed && !k->shutdown && s->reachable;
}

/* a status, with the generation where the command had one */
static void ks_oams_status(KSim *k, int action, int code, uint32_t value, int gen)
{
    if (gen >= 0) {
        KS_SEND(k, KR_OAMS_STATUS2, action, code, value, gen & 0xff);
    } else {
        KS_SEND(k, KR_OAMS_STATUS, action, code, value);
    }
}

/* the operation in flight ends: its one terminal status */
static void ks_oams_finish(KSim *k, int code, uint32_t value)
{
    KsOams *s = KS_OAMS(k);
    int action = s->action, gen = s->op_gen;

    s->op = false;
    s->rewinding = s->arrived = false;
    ks_oams_status(k, action, code, value, gen);
}

/* ---- the bays' reports ---- */

static void ks_oams_tray_send(KSim *k, int b)
{
    KsOams *s = KS_OAMS(k);
    KsOamsBay *y = &s->bay[b];
    const KsOamsTag *t = y->tag == 1 ? &y->spool : &y->setting;
    bool shown = y->state == OAMS_T_DECODED;
    const uint8_t *bytes[8] = { NULL, NULL, (const uint8_t *)t->code, (const uint8_t *)t->material };
    int64_t v[8] = { b, y->state, shown ? (int64_t)strlen(t->code) : 0, shown ? (int64_t)strlen(t->material) : 0,
                     shown ? t->rgba : 0, shown ? t->nozzle_min : 0, shown ? t->nozzle_max : 0 };

    ks_send_bytes(k, KR_OAMS_TRAY, v, bytes);
}

/* the state a bay reports now (a read in progress is OAMS_T_READING) */
static int ks_oams_tray_state(const KsOamsBay *y)
{
    if (!y->present) {
        return OAMS_T_EMPTY;
    }
    if (y->reading) {
        return OAMS_T_READING;
    }
    if (y->tag == 1) {
        return OAMS_T_DECODED;
    }
    if (y->tag == 2) {
        return OAMS_T_FAILED;
    }
    return y->stored ? OAMS_T_DECODED : OAMS_T_NO_TAG;
}

/* a bay's report changed: pushed to the host (C1 4.7.1) */
static void ks_oams_tray_changed(KSim *k, int b)
{
    KsOams *s = KS_OAMS(k);
    int now = ks_oams_tray_state(&s->bay[b]);

    if (now != s->bay[b].state || now == OAMS_T_DECODED) {
        s->bay[b].state = now;
        if (k->configured && !k->shutdown) {
            ks_oams_tray_send(k, b);
        }
    }
}

/* ---- the unit's own loop ---- */

static void ks_oams_stats(KSim *k)
{
    KsOams *s = KS_OAMS(k);
    int i, hub[4] = { 0 }, f1s[4] = { 0 };

    for (i = 0; i < s->bays && i < 4; i++) {
        f1s[i] = s->bay[i].present;
        hub[i] = s->loaded == i || (s->op && s->op_bay == i);
    }
    KS_SEND(k, KR_OAMS_STATS, ks_oams_float(s->fps), hub[0], hub[1], hub[2], hub[3], f1s[0], f1s[1], f1s[2], f1s[3], s->encoder);
}

static void ks_oams_motion(KSim *k)
{
    KsOams *s = KS_OAMS(k);
    double step = (s->rewinding || s->action == OAMS_ST_UNLOADING ? OAMS_RETRACT_MM_S : OAMS_FEED_MM_S) * OAMS_CLICKS_PER_MM * OAMS_TICK_US / 1e6;

    if (!s->op) {
        return;
    }
    if (s->rewinding || s->action == OAMS_ST_UNLOADING) {
        double d = step < s->fed ? step : s->fed;

        s->fed -= d;
        s->encoder -= (uint32_t)(d + 0.5);
        if (s->fed > 0) {
            return;
        }
        if (s->action == OAMS_ST_UNLOADING) {
            s->loaded = -1;
            s->out_clicks = 0;
            ks_oams_finish(k, OAMS_OK, 0);
        } else {
            ks_oams_finish(k, s->result, s->value);
        }
        return;
    }
    s->fed += step;
    s->encoder += (uint32_t)(step + 0.5);
    if (s->fed > s->limit + OAMS_OVERRUN_MM * OAMS_CLICKS_PER_MM) {
        /* the bridge's rule: past the path's length by 200 mm without the arrival - stopped and pulled back to park */
        s->result = OAMS_TIMEOUT;
        s->value = OAMS_R_FEED_OVERRUN;
        s->rewinding = true;
    }
}

static void ks_oams_dryer_tick(KSim *k)
{
    KsOams *s = KS_OAMS(k);

    switch (s->dryer_state) {
    case OAMS_D_PREHEAT:
        s->dryer_state = OAMS_D_TIMED;
        break;
    case OAMS_D_TIMED:
        if (s->dryer_left_s) {
            s->dryer_left_s--;
        }
        if (!s->dryer_left_s) {
            s->dryer_state = s->dryer_hold ? OAMS_D_HOLD : OAMS_D_COOLDOWN;
        }
        break;
    case OAMS_D_COOLDOWN:
        s->dryer_state = OAMS_D_OFF;
        break;
    }
}

static void ks_oams_tick(KSim *k, KsTimer *tm)
{
    KsOams *s = KS_OAMS(k);
    int b;

    s->ticks++;
    ks_oams_sync(k);
    if (s->armed && !k->shutdown && k->now - s->heard > (uint64_t)s->watchdog_ms * (uint64_t)k->freq / 1000) {
        /* the host watchdog fires (C1 6.2) */
        s->lost = true;
        s->armed = false;
        s->system_fault = OAMS_F_HOST_LOST;
        ks_shutdown(k, "Host communication lost");
    }
    if (!k->shutdown) {
        ks_oams_motion(k);
    }
    for (b = 0; b < s->bays; b++) {
        KsOamsBay *y = &s->bay[b];

        if (y->reading && !--y->reading) {
            ks_oams_tray_changed(k, b);
        }
        if (y->writing && !--y->writing) {
            if (k->configured && !k->shutdown) {
                KS_SEND(k, KR_OAMS_TRAY_WRITE, b, 5);
            }
            ks_oams_tray_changed(k, b);
        }
    }
    if (s->ticks % 10 == 0 && ks_oams_dryer(s)) {
        ks_oams_dryer_tick(k);
    }
    if (k->configured && !k->shutdown) {
        if (s->ticks % 2 == 0) {
            ks_oams_stats(k);
        }
        if (s->ticks % 10 == 0) {
            KS_SEND(k, KR_OAMS_CURRENT, ks_oams_float(s->op ? 0.35f : 0.0f));
        }
    }
    ks_timer_set(k, tm, tm->t + ks_us(k, OAMS_TICK_US));
}

/* ---- the hooks ---- */

static void ks_oams_dict(KSim *k, int depth, char key[4][KS_JSON_TEXT], int index, const char *text, bool is_string)
{
    KsOams *s = KS_OAMS(k);

    if (depth != 2 || strcmp(key[0], "config")) {
        return;
    }
    if (!strcmp(key[1], "AMS_FAMILY") && strstr(text, "ams")) {
        s->model = !strcmp(text, "ams_ht") ? OAMS_HT : !strcmp(text, "ams2") ? OAMS_AMS2 : OAMS_AMS1;
        if (!s->bays) {
            s->bays = s->model == OAMS_HT ? 1 : 4;
        }
    } else if (!strcmp(key[1], "AMS_BAYS")) {
        s->bays = atoi(text) > 0 && atoi(text) <= 4 ? atoi(text) : 4;
    } else if (!strcmp(key[1], "HOST_WATCHDOG_MS")) {
        s->watchdog_ms = atoi(text);
    }
}

static void ks_oams_init(KSim *k)
{
    KsOams *s = KS_OAMS(k);
    int b;

    if (!s->model) {
        return;
    }
    if (!s->watchdog_ms) {
        s->watchdog_ms = OAMS_WATCHDOG_MS;
    }
    s->loaded = -1;
    s->reachable = true;
    s->rh_centipercent = 4000;          /* a room's air: 40 %, 22 C (chosen) */
    s->temp_centic = 2200;
    s->door_closed = true;
    s->fps = 0.5f;                      /* the buffer at rest */
    for (b = 0; b < 4; b++) {
        s->bay[b].percent = 100;
    }
    s->tick.fn = ks_oams_tick;
}

/* the unit starts (power, or Klipper's reset): a new session; the spools, the filament where it is and a dry go on */
static void ks_oams_start(KSim *k)
{
    KsOams *s = KS_OAMS(k);

    if (!ks_oams_is(k)) {
        return;
    }
    s->armed = s->lost = false;
    s->op = false;
    s->rewinding = s->arrived = false;
    s->follower = false;
    s->commands_seen = k->commands;
    s->heard = k->now;
    if (s->system_fault == OAMS_F_HOST_LOST) {
        s->system_fault = OAMS_F_NONE;
    }
    s->tick.at = 0;                     /* (the engine's heap was emptied) */
    ks_timer_set(k, &s->tick, k->now + ks_us(k, OAMS_TICK_US));
}

/* a shutdown (emergency_stop, the watchdog, an error): motion stops, and the pending operation gets its terminal */
static void ks_oams_shutdown(KSim *k)
{
    KsOams *s = KS_OAMS(k);

    if (!ks_oams_is(k)) {
        return;
    }
    s->follower = false;
    s->armed = false;
    if (s->op) {
        ks_oams_finish(k, s->lost ? OAMS_SESSION_LOST : OAMS_ERR, s->lost ? OAMS_R_HOST_SESSION_LOST : OAMS_R_NONE);
    }
}

/* ---- the commands ---- */

static void ks_oams_ignore(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
}

static void ks_oams_config_ptfe(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_OAMS(k)->ptfe = a[0];
}

/*
 * Klipper's config_reset.  As the bridge's virtual MCU takes it: in or out of a shutdown (C1 6.7; oams.py
 * reattach_session).  Any other chip: as Klipper's firmware, only while shut down.
 */
static void ks_oams_config_reset(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);

    if (!ks_oams_is(k)) {
        if (!k->shutdown) {
            ks_shutdown(k, "config_reset only available when shutdown");
        } else {
            ks_config_clear(k);
        }
        return;
    }
    if (s->op) {
        ks_oams_finish(k, OAMS_SESSION_LOST, OAMS_R_HOST_SESSION_LOST);
    }
    ks_config_clear(k);
    s->armed = s->lost = false;
    s->follower = false;
}

/* a load or a calibration asked for: refused at once, or begun (its terminal comes when it ends) */
static void ks_oams_begin(KSim *k, int action, int bay, int gen, uint32_t clicks, uint32_t max_clicks)
{
    KsOams *s = KS_OAMS(k);
    bool positioning = false;
    int b;

    for (b = 0; b < s->bays; b++) {
        positioning |= s->bay[b].reading > 0;
    }
    if (!ks_oams_admitted(k)) {
        ks_oams_status(k, action, OAMS_ERR, OAMS_R_NONE, gen);
    } else if (s->op || positioning) {
        ks_oams_status(k, action, OAMS_BUSY, OAMS_R_NONE, gen);
    } else if (bay < 0 || bay >= s->bays) {
        ks_oams_status(k, action, OAMS_ERR, OAMS_R_NONE, gen);
    } else if (s->loaded >= 0) {
        ks_oams_status(k, action, action == OAMS_ST_CALIBRATING ? OAMS_BUSY : OAMS_ALREADY, OAMS_R_NONE, gen);
    } else if (!s->bay[bay].present) {
        ks_oams_status(k, action, OAMS_NO_SPOOL, OAMS_R_NO_SPOOL, gen);
    } else if (action == OAMS_ST_LOADING && !clicks) {
        ks_oams_status(k, action, OAMS_UNCALIBRATED, OAMS_R_NONE, gen);
    } else {
        s->op = true;
        s->action = action;
        s->op_bay = bay;
        s->op_gen = gen;
        s->fed = 0;
        s->arrived = s->rewinding = false;
        s->limit = action == OAMS_ST_CALIBRATING ? max_clicks : clicks;
        s->follower = false;
    }
}

static void ks_oams_load(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_begin(k, OAMS_ST_LOADING, a[0], -1, KS_OAMS(k)->ptfe, 0);
}

static void ks_oams_load2(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_begin(k, OAMS_ST_LOADING, a[0], a[1], KS_OAMS(k)->ptfe, 0);
}

static void ks_oams_load3(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    if (a[2]) {
        KS_OAMS(k)->ptfe = a[2];
    }
    ks_oams_begin(k, OAMS_ST_LOADING, a[0], a[1], a[2], 0);
}

static void ks_oams_calibrate(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_begin(k, OAMS_ST_CALIBRATING, a[0], -1, 0, OAMS_CAL_DEFAULT_CLICKS);
}

static void ks_oams_calibrate2(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_begin(k, OAMS_ST_CALIBRATING, a[0], a[1], 0, OAMS_CAL_DEFAULT_CLICKS);
}

static void ks_oams_calibrate3(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    uint32_t max = a[2] ? a[2] : OAMS_CAL_DEFAULT_CLICKS;

    ks_oams_begin(k, OAMS_ST_CALIBRATING, a[0], a[1], 0, max < OAMS_CAL_MAX_CLICKS ? max : OAMS_CAL_MAX_CLICKS);
}

/* the hub sensor's calibration: a Cortex Bridge unit has none (AMS_HT_CAP_HUB_HES_CALIBRATION=0) */
static void ks_oams_hub_hes(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_status(k, OAMS_ST_CALIBRATING, OAMS_ERR, OAMS_R_NONE, -1);
}

static void ks_oams_hub_hes2(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_status(k, OAMS_ST_CALIBRATING, OAMS_ERR, OAMS_R_NONE, a[1]);
}

/* the host saw the filament arrive (its buffer reading): a load succeeds with the distance fed; a calibration measures and pulls back */
static void ks_oams_arrived(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);

    ks_oams_sync(k);
    if (!s->op || s->rewinding || s->action == OAMS_ST_UNLOADING || (s->op_gen >= 0 && (s->op_gen & 0xff) != (a[0] & 0xff))) {
        return;
    }
    if (s->action == OAMS_ST_LOADING) {
        s->loaded = s->op_bay;
        s->out_clicks = s->fed;
        s->follower = true;             /* the AMS follows the extruder from here */
        ks_oams_finish(k, OAMS_OK, (uint32_t)(s->fed + 0.5));
    } else {
        s->result = OAMS_OK;
        s->value = (uint32_t)(s->fed + 0.5);
        s->rewinding = true;
    }
}

static void ks_oams_unload_with(KSim *k, int gen)
{
    KsOams *s = KS_OAMS(k);

    if (!ks_oams_admitted(k)) {
        ks_oams_status(k, OAMS_ST_UNLOADING, OAMS_ERR, OAMS_R_NONE, gen);
    } else if (s->op) {
        ks_oams_status(k, OAMS_ST_UNLOADING, OAMS_BUSY, OAMS_R_NONE, gen);
    } else if (s->loaded < 0) {
        ks_oams_status(k, OAMS_ST_UNLOADING, OAMS_ERR, OAMS_R_NONE, gen);
    } else {
        s->op = true;
        s->action = OAMS_ST_UNLOADING;
        s->op_bay = s->loaded;
        s->op_gen = gen;
        s->fed = s->out_clicks;
        s->follower = false;
    }
}

static void ks_oams_unload(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_unload_with(k, -1);
}

static void ks_oams_unload2(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_unload_with(k, a[0]);
}

/* the filament is clear of the head (AMS_CAP_HOST_UNLOAD_CLEAR): nothing to wait for in this model */
static void ks_oams_unload_clear(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_sync(k);
}

static void ks_oams_cancel(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);

    ks_oams_sync(k);
    if (s->op && !s->rewinding && s->action != OAMS_ST_UNLOADING) {
        s->result = OAMS_CANCELLED;
        s->value = OAMS_R_NONE;
        s->rewinding = true;
    } else if (!s->op) {
        ks_oams_status(k, OAMS_ST_LOADING, OAMS_CANCELLED, OAMS_R_NONE, -1);
    }
}

/* the follower: forward only (AMS_CAP_REVERSE_FOLLOWER=0, no standby); a disable is always taken */
static void ks_oams_follower(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);
    int enable = a[0], forward = a[1] == 1;

    if (!enable) {
        ks_oams_sync(k);
        s->follower = false;
        KS_SEND(k, KR_OAMS_STATUS, OAMS_ST_STOPPED, OAMS_OK, 0);
    } else if (enable != 1 || !forward) {
        KS_SEND(k, KR_OAMS_STATUS, forward ? OAMS_ST_FORWARD : OAMS_ST_REVERSE, OAMS_ERR, 0);
    } else if (!ks_oams_admitted(k)) {
        KS_SEND(k, KR_OAMS_STATUS, OAMS_ST_FORWARD, OAMS_ERR, 0);
    } else if (s->op) {
        KS_SEND(k, KR_OAMS_STATUS, OAMS_ST_FORWARD, OAMS_BUSY, 0);
    } else {
        s->follower = s->loaded >= 0;
        KS_SEND(k, KR_OAMS_STATUS, OAMS_ST_FORWARD, OAMS_OK, 0);
    }
}

static void ks_oams_query_spool(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_SEND(k, KR_OAMS_SPOOL, KS_OAMS(k)->loaded >= 0 ? KS_OAMS(k)->loaded : 255);
}

static int ks_oams_motion_state(const KsOams *s)
{
    int b;

    for (b = 0; b < s->bays; b++) {
        if (s->bay[b].reading) {
            return OAMS_M_POSITIONING;
        }
    }
    if (s->motion_fault) {
        return OAMS_M_FAULT;
    }
    if (s->op && (s->action == OAMS_ST_UNLOADING || s->rewinding)) {
        return OAMS_M_UNLOAD;
    }
    if (s->op) {
        return OAMS_M_LOAD;
    }
    return s->follower ? OAMS_M_FOLLOW : OAMS_M_IDLE;
}

static void ks_oams_board_status(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);
    bool here = s->bay[0].present, hub = s->loaded == 0 || (s->op && s->op_bay == 0);

    KS_SEND(k, KR_OAMS_BOARD, here ? 3100 : 1200, here, hub ? 3000 : 1100, hub, s->door_closed ? 3200 : 900, s->door_closed,
            (int32_t)s->encoder, (int32_t)(s->fps * 1000), 0, 0, 0, 1);
}

static void ks_oams_domain_status(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);
    int m = ks_oams_motion_state(s);
    int stage = m == OAMS_M_LOAD ? OAMS_STAGE_TO_BUFFER : m == OAMS_M_UNLOAD ? OAMS_STAGE_UNLOAD_TO_HUB
              : m == OAMS_M_FOLLOW ? OAMS_STAGE_FOLLOW : OAMS_STAGE_STOPPED;

    KS_SEND(k, KR_OAMS_DOMAIN, m, stage, s->motion_fault, s->dryer_state, s->dryer_fault, s->system_fault);
}

static void ks_oams_dryer_status(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);
    bool on = s->dryer_state != OAMS_D_OFF;

    /* (no heat yet: the chamber at the room's temperature) */
    KS_SEND(k, KR_OAMS_DRYER, s->dryer_state, s->dryer_fault, s->dryer_target, (int16_t)s->temp_centic, (int16_t)s->temp_centic,
            (uint32_t)(s->rh_centipercent * 2), s->dryer_left_s, 0, on ? 300 : 0, on ? 2400 : 0, on ? 300 : 0, 1, 0, s->door_closed);
}

static void ks_oams_environment(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);

    KS_SEND(k, KR_OAMS_ENV, s->rh_centipercent, s->temp_centic, 1);
}

static uint32_t ks_oams_le32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void ks_oams_identity(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    const uint8_t *i = KS_OAMS(k)->identity;

    KS_SEND(k, KR_OAMS_IDENTITY, ks_oams_le32(i), ks_oams_le32(i + 4), ks_oams_le32(i + 8));
}

static void ks_oams_link(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_SEND(k, KR_OAMS_LINK, KS_OAMS(k)->reachable);
}

static void ks_oams_tray_info(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);

    if (a[0] < s->bays) {
        s->bay[a[0]].state = ks_oams_tray_state(&s->bay[a[0]]);
        ks_oams_tray_send(k, a[0]);
    }
}

static void ks_oams_tray_read(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);
    int b = a[0];

    ks_oams_sync(k);
    if (b < 0 || b >= s->bays) {
        KS_SEND(k, KR_OAMS_TRAY_READ, b, 2);
    } else if (k->shutdown || !s->reachable) {
        KS_SEND(k, KR_OAMS_TRAY_READ, b, 4);
    } else if (s->op || s->bay[b].reading || s->bay[b].writing) {
        KS_SEND(k, KR_OAMS_TRAY_READ, b, 1);
    } else if (!s->bay[b].present) {
        KS_SEND(k, KR_OAMS_TRAY_READ, b, 3);
    } else {
        KS_SEND(k, KR_OAMS_TRAY_READ, b, 0);
        s->bay[b].reading = OAMS_READ_TICKS;
        ks_oams_tray_changed(k, b);
    }
}

static bool ks_oams_printable(const uint8_t *p, int n, int max)
{
    int i;

    if (n > max) {
        return false;
    }
    for (i = 0; i < n; i++) {
        if (p[i] < 0x20 || p[i] > 0x7e) {
            return false;
        }
    }
    return true;
}

static void ks_oams_set_tray(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);
    int b = a[0];
    const uint8_t *code = k->arg_bytes[1], *material = k->arg_bytes[2];

    ks_oams_sync(k);
    if (b < 0 || b >= s->bays) {
        KS_SEND(k, KR_OAMS_TRAY_WRITE, b, 2);
    } else if (k->shutdown || !s->reachable) {
        KS_SEND(k, KR_OAMS_TRAY_WRITE, b, 4);
    } else if (s->op || s->bay[b].reading || s->bay[b].writing) {
        KS_SEND(k, KR_OAMS_TRAY_WRITE, b, 1);
    } else if (!ks_oams_printable(code, a[1], 6) || !ks_oams_printable(material, a[2], 8)) {
        KS_SEND(k, KR_OAMS_TRAY_WRITE, b, 7);
    } else {
        KsOamsTag *t = &s->bay[b].setting;

        memset(t, 0, sizeof(*t));
        memcpy(t->code, code, a[1]);
        memcpy(t->material, material, a[2]);
        t->rgba = a[3];
        t->nozzle_min = a[4];
        t->nozzle_max = a[5];
        s->bay[b].stored = true;
        s->bay[b].writing = OAMS_WRITE_TICKS;
        KS_SEND(k, KR_OAMS_TRAY_WRITE, b, 0);
    }
}

/* a dryer request: its result, at once (C1 4.4) */
static int ks_oams_dryer_admit(KSim *k)
{
    KsOams *s = KS_OAMS(k);

    if (!ks_oams_dryer(s)) {
        return OAMS_REQ_UNAVAILABLE;
    }
    if (!ks_oams_admitted(k)) {
        return OAMS_REQ_FAULTED;
    }
    return s->dryer_fault ? OAMS_REQ_FAULTED : OAMS_REQ_OK;
}

static void ks_oams_dryer_start_with(KSim *k, uint32_t target, uint32_t duration, bool hold, bool rotate)
{
    KsOams *s = KS_OAMS(k);
    uint32_t lo = 3000, hi = s->model == OAMS_HT ? 8000 : 6500;
    int r = ks_oams_dryer_admit(k);

    if (r == OAMS_REQ_OK && s->dryer_state != OAMS_D_OFF) {
        r = OAMS_REQ_BUSY;
    } else if (r == OAMS_REQ_OK && s->model == OAMS_AMS2 && s->loaded >= 0) {
        r = OAMS_REQ_BUSY;              /* the AMS 2 Pro does not dry while filament is out (AMS_CAP_DRYER_REQUIRES_UNLOADED) */
    } else if (r == OAMS_REQ_OK && (!duration || duration > 48 * 3600 || (rotate && s->model != OAMS_AMS2))) {
        r = OAMS_REQ_BAD_PARAM;
    }
    if (r == OAMS_REQ_OK) {
        s->dryer_target = target < lo ? lo : target > hi ? hi : target;
        s->dryer_left_s = duration;
        s->dryer_hold = hold;
        s->dryer_state = OAMS_D_PREHEAT;
    }
    KS_SEND(k, KR_OAMS_DRYER_RESULT, r);
}

static void ks_oams_dryer_start(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_dryer_start_with(k, a[0], a[1], a[2], false);
}

static void ks_oams_dryer_start2(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_oams_dryer_start_with(k, a[0], a[1], a[2], a[3]);
}

static void ks_oams_dryer_stop(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);
    int r = ks_oams_dryer_admit(k);

    if (r == OAMS_REQ_OK && s->dryer_state != OAMS_D_OFF) {
        s->dryer_state = OAMS_D_COOLDOWN;
        s->dryer_left_s = 0;
    }
    KS_SEND(k, KR_OAMS_DRYER_RESULT, r);
}

static void ks_oams_vent_tuning(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_SEND(k, KR_OAMS_DRYER_RESULT, ks_oams_dryer(KS_OAMS(k)) ? OAMS_REQ_OK : OAMS_REQ_UNAVAILABLE);
}

/* not a force-clear: a fault whose cause is still there stays (C1 6.3); none is ever caused yet but the host's loss */
static void ks_oams_clear_fault(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);

    ks_oams_sync(k);
    if (k->shutdown || !s->reachable) {
        KS_SEND(k, KR_OAMS_DRYER_RESULT, OAMS_REQ_FAULTED);
        return;
    }
    s->motion_fault = s->dryer_fault = 0;
    if (s->system_fault != OAMS_F_HOST_LOST) {
        s->system_fault = 0;
    }
    KS_SEND(k, KR_OAMS_DRYER_RESULT, OAMS_REQ_OK);
}

static const KsCmd ks_oams_cmds[] = {
    { "config_reset", ks_oams_config_reset, KS_IN_SHUTDOWN },
    { "config_oams_buffer upper=%u lower=%u is_reversed=%u", ks_oams_ignore },
    { "config_oams_f1s_hes on1=%u on2=%u on3=%u on4=%u is_above=%u", ks_oams_ignore },
    { "config_oams_hub_hes on1=%u on2=%u on3=%u on4=%u is_above=%u", ks_oams_ignore },
    { "config_oams_pid kp=%u ki=%u kd=%u target=%u", ks_oams_ignore },
    { "config_oams_ptfe length=%u", ks_oams_config_ptfe },
    { "config_oams_current_pid kp=%u ki=%u kd=%u target=%u", ks_oams_ignore },
    { "config_oams_logger idx=%u", ks_oams_ignore },
    { "oams_cmd_load_spool spool=%c", ks_oams_load },
    { "oams_cmd_load_spool2 spool=%c gen=%c", ks_oams_load2 },
    { "oams_cmd_load_spool3 spool=%c gen=%c clicks=%u", ks_oams_load3 },
    { "oams_cmd_load_arrived gen=%c", ks_oams_arrived },
    { "oams_cmd_unload_spool", ks_oams_unload },
    { "oams_cmd_unload_spool2 gen=%c", ks_oams_unload2 },
    { "oams_cmd_unload_clear gen=%c", ks_oams_unload_clear },
    { "oams_cmd_load_spool_cancel", ks_oams_cancel },
    { "oams_cmd_follower enable=%c direction=%c", ks_oams_follower },
    { "oams_cmd_calibrate_ptfe_length spool=%c", ks_oams_calibrate },
    { "oams_cmd_calibrate_ptfe_length2 spool=%c gen=%c", ks_oams_calibrate2 },
    { "oams_cmd_calibrate_ptfe_length3 spool=%c gen=%c max_clicks=%u", ks_oams_calibrate3 },
    { "oams_cmd_calibrate_hub_hes spool=%c", ks_oams_hub_hes },
    { "oams_cmd_calibrate_hub_hes2 spool=%c gen=%c", ks_oams_hub_hes2 },
    { "oams_cmd_query_spool", ks_oams_query_spool },
    { "ams_ht_get_board_sensor_status", ks_oams_board_status },
    { "ams_ht_get_domain_status", ks_oams_domain_status, KS_IN_SHUTDOWN },
    { "ams_ht_get_dryer_status", ks_oams_dryer_status, KS_IN_SHUTDOWN },
    { "ams_get_environment", ks_oams_environment, KS_IN_SHUTDOWN },
    { "ams_get_identity", ks_oams_identity, KS_IN_SHUTDOWN },
    { "ams_get_link_status", ks_oams_link, KS_IN_SHUTDOWN },
    { "ams_get_tray_info bay=%c", ks_oams_tray_info, KS_IN_SHUTDOWN },
    { "ams_tray_read bay=%c", ks_oams_tray_read },
    { "ams_set_tray_info bay=%c code=%*s material=%*s color_rgba=%u nozzle_min_c=%hu nozzle_max_c=%hu", ks_oams_set_tray },
    { "ams_ht_dryer_start target_centic=%hu duration_s=%u hold_after=%c", ks_oams_dryer_start },
    { "ams_ht_dryer_start2 target_centic=%hu duration_s=%u hold_after=%c rotate=%c", ks_oams_dryer_start2 },
    { "ams_ht_dryer_stop", ks_oams_dryer_stop },
    { "ams_dryer_vent_tuning rise_mgm3=%hu flat_mgm3=%hu hold_s=%hu min_open_s=%hu max_open_s=%hu min_interval_s=%hu "
      "max_interval_s=%hu cooldown_centic=%hu enable=%c", ks_oams_vent_tuning },
    { "ams_ht_clear_fault", ks_oams_clear_fault },
    { NULL }
};

KSIM_REGISTER(oams, ks_oams_cmds, ks_oams_rsps, ks_oams_init,
              .state_size = sizeof(KsOams), .dict = ks_oams_dict, .start = ks_oams_start, .shutdown = ks_oams_shutdown);

/* ---- what the bridge (cortex_bridge.c.inc) sets: the AMS's identity, its bays, its link ---- */

static void ks_oams_set_identity(KSim *k, const uint8_t identity[12])
{
    memcpy(KS_OAMS(k)->identity, identity, 12);
}

/* the AMS's link to the bridge (C1 7.2, AMS_CAP_LINK_STATUS): pushed on every change */
static void __attribute__((unused)) ks_oams_set_link(KSim *k, bool reachable)
{
    KsOams *s = KS_OAMS(k);

    if (s->reachable != reachable) {
        s->reachable = reachable;
        if (k->configured && !k->shutdown) {
            KS_SEND(k, KR_OAMS_LINK, reachable);
        }
    }
}

/*
 * A bay as the person at the printer left it: no spool (present false), or a spool whose filament is in
 * the inlet, with a Bambu tag (tag 1, its summary), no tag (0) or one that can't be read (2).  A spool put
 * in is read: its report goes "reading" and, 2 s later, what was read.
 */
static void ks_oams_set_bay(KSim *k, int b, bool present, int tag, const KsOamsTag *spool, int percent)
{
    KsOams *s = KS_OAMS(k);
    KsOamsBay *y;
    bool was;

    if (b < 0 || b >= s->bays) {
        return;
    }
    y = &s->bay[b];
    was = y->present;
    y->present = present;
    y->tag = tag;
    if (spool) {
        y->spool = *spool;
    }
    y->percent = percent;
    if (present && (!was || y->state != OAMS_T_READING)) {
        y->reading = OAMS_READ_TICKS;   /* the AMS turns the spool past its reader */
    } else if (!present) {
        y->reading = 0;
    }
    ks_oams_tray_changed(k, b);
}

/* ---- the dictionary: our own (no firmware file), with what C1 says a bridge's unit publishes ---- */

typedef struct KsOamsConst {
    const char *name;
    int value[3];                       /* AMS 1, AMS 2 Pro, AMS HT; INT32_MIN: not published by that model */
} KsOamsConst;

#define KS_OAMS_NO  INT32_MIN

static const KsOamsConst ks_oams_consts[] = {
    { "CLOCK_FREQ", { OAMS_CLOCK_FREQ, OAMS_CLOCK_FREQ, OAMS_CLOCK_FREQ } },
    { "STATS_SUMSQ_BASE", { 256, 256, 256 } },
    { "OAMS_PROTOCOL_VERSION", { 3, 3, 3 } },
    { "AMS_CAPABILITY_SCHEMA_VERSION", { 5, 5, 5 } },
    { "HOST_WATCHDOG_MS", { OAMS_WATCHDOG_MS, OAMS_WATCHDOG_MS, OAMS_WATCHDOG_MS } },
    { "AMS_BAYS", { 4, 4, 1 } },
    { "OAMS_STATUS_LOADING", { 0, 0, 0 } },
    { "OAMS_STATUS_UNLOADING", { 1, 1, 1 } },
    { "OAMS_STATUS_CALIBRATING", { 6, 6, 6 } },
    { "OAMS_STATUS_ERROR", { 7, 7, 7 } },
    { "OAMS_OP_CODE_SUCCESS", { 0, 0, 0 } },
    { "OAMS_OP_CODE_ERROR_UNSPECIFIED", { 1, 1, 1 } },
    { "OAMS_OP_CODE_ERROR_BUSY", { 2, 2, 2 } },
    { "OAMS_OP_CODE_SPOOL_ALREADY_IN_BAY", { 3, 3, 3 } },
    { "OAMS_OP_CODE_NO_SPOOL_IN_BAY", { 4, 4, 4 } },
    { "OAMS_OP_CODE_ERROR_KLIPPER_CALL", { 5, 5, 5 } },
    { "OAMS_OP_CODE_CANCEL_LOAD_SPOOL", { 6, 6, 6 } },
    { "OAMS_OP_CODE_TIMEOUT", { 7, 7, 7 } },
    { "OAMS_OP_CODE_UNCALIBRATED", { 8, 8, 8 } },
    { "OAMS_OP_CODE_SESSION_LOST", { 9, 9, 9 } },
    { "OAMS_FOLLOWER_REVERSE", { 0, 0, 0 } },
    { "OAMS_FOLLOWER_FORWARD", { 1, 1, 1 } },
    /* a bridge's unit, as C1 describes it */
    { "AMS_CAP_F1S_NORMAL_MOTION", { 1, 1, 1 } },
    { "AMS_CAP_HOST_ARRIVAL_CONFIRM", { 1, 1, 1 } },
    { "AMS_CAP_HOST_UNLOAD_CLEAR", { 1, 1, 1 } },
    { "AMS_CAP_PTFE_CALIBRATION", { 1, 1, 1 } },
    { "AMS_HT_CAP_PTFE_CALIBRATION", { 0, 0, 0 } },
    { "AMS_HT_CAP_HUB_HES_CALIBRATION", { 0, 0, 0 } },
    { "AMS_CAP_FPS_TOOLHEAD", { 1, 1, 1 } },
    { "AMS_CAP_REVERSE_FOLLOWER", { 0, 0, 0 } },
    { "AMS_CAP_FOLLOWER_STANDBY", { 0, 0, 0 } },
    { "AMS_CAP_LINK_STATUS", { 1, 1, 1 } },
    { "AMS_CAP_TRAY_INFO", { 1, 1, 1 } },
    { "AMS_CAP_TRAY_READ", { 1, 1, 1 } },
    { "AMS_CAP_TRAY_WRITE", { 1, 1, 1 } },
    { "AMS_CAP_OP_REASON", { 1, 1, 1 } },
    { "AMS_CAP_ARRIVAL_DISTANCE", { 1, 1, 1 } },
    { "AMS_CAP_HOST_SENSOR_CONFIGURATION", { 0, 0, 0 } },
    { "AMS_CAP_RUNTIME_PID_TUNING", { 0, 0, 0 } },
    { "AMS_CAP_LOGGER_CONTROL", { 0, 0, 0 } },
    { "AMS_CAP_ERROR_LED_CONTROL", { 0, 0, 0 } },
    { "AMS_CAP_RFID_TRANSPORT", { 0, 0, 0 } },
    { "AMS_CAP_BOARD_TELEMETRY", { 0, 0, 1 } },
    { "AMS_PTFE_CALIBRATION_DEFAULT_MAX_CLICKS", { OAMS_CAL_DEFAULT_CLICKS, OAMS_CAL_DEFAULT_CLICKS, OAMS_CAL_DEFAULT_CLICKS } },
    { "AMS_PTFE_CALIBRATION_MAX_CLICKS", { OAMS_CAL_MAX_CLICKS, OAMS_CAL_MAX_CLICKS, OAMS_CAL_MAX_CLICKS } },
    { "AMS_REASON_FEED_OVERRUN", { OAMS_R_FEED_OVERRUN, OAMS_R_FEED_OVERRUN, OAMS_R_FEED_OVERRUN } },
    { "AMS_REASON_FEED_STALLED", { OAMS_R_FEED_STALLED, OAMS_R_FEED_STALLED, OAMS_R_FEED_STALLED } },
    { "AMS_REASON_ARRIVAL_ACK_TIMEOUT", { OAMS_R_ARRIVAL_ACK_TIMEOUT, OAMS_R_ARRIVAL_ACK_TIMEOUT, OAMS_R_ARRIVAL_ACK_TIMEOUT } },
    { "AMS_REASON_MOVING_NOT_OBSERVED", { OAMS_R_MOVING_NOT_OBSERVED, OAMS_R_MOVING_NOT_OBSERVED, OAMS_R_MOVING_NOT_OBSERVED } },
    { "AMS_REASON_RETRACT_TIMEOUT", { OAMS_R_RETRACT_TIMEOUT, OAMS_R_RETRACT_TIMEOUT, OAMS_R_RETRACT_TIMEOUT } },
    { "AMS_REASON_FOLLOW_NOT_CONFIRMED", { OAMS_R_FOLLOW_NOT_CONFIRMED, OAMS_R_FOLLOW_NOT_CONFIRMED, OAMS_R_FOLLOW_NOT_CONFIRMED } },
    { "AMS_REASON_STOP_NOT_CONFIRMED", { OAMS_R_STOP_NOT_CONFIRMED, OAMS_R_STOP_NOT_CONFIRMED, OAMS_R_STOP_NOT_CONFIRMED } },
    { "AMS_REASON_FEED_DISTANCE_TIMEOUT", { OAMS_R_FEED_DISTANCE_TIMEOUT, OAMS_R_FEED_DISTANCE_TIMEOUT, OAMS_R_FEED_DISTANCE_TIMEOUT } },
    { "AMS_REASON_ODOMETER_LOST", { OAMS_R_ODOMETER_LOST, OAMS_R_ODOMETER_LOST, OAMS_R_ODOMETER_LOST } },
    { "AMS_REASON_NO_SPOOL", { OAMS_R_NO_SPOOL, OAMS_R_NO_SPOOL, OAMS_R_NO_SPOOL } },
    { "AMS_REASON_HOST_SESSION_LOST", { OAMS_R_HOST_SESSION_LOST, OAMS_R_HOST_SESSION_LOST, OAMS_R_HOST_SESSION_LOST } },
    { "AMS_REASON_UNIT_SILENT", { OAMS_R_UNIT_SILENT, OAMS_R_UNIT_SILENT, OAMS_R_UNIT_SILENT } },
    { "AMS_REASON_ERROR_BASE", { OAMS_R_ERROR_BASE, OAMS_R_ERROR_BASE, OAMS_R_ERROR_BASE } },
    /* the dryers: the AMS 2 Pro's 30 to 65 C, the AMS HT's 30 to 80 C */
    { "AMS_DRYER", { 0, 1, 1 } },
    { "AMS_HT_DRYER", { 0, 1, 1 } },
    { "AMS_CAP_HEATER_CONTROL", { 0, 1, 1 } },
    { "AMS_HT_MIN_TARGET_CENTIC", { KS_OAMS_NO, 3000, 3000 } },
    { "AMS_HT_MAX_TARGET_CENTIC", { KS_OAMS_NO, 6500, 8000 } },
    { "AMS_CAP_DRYER_VENT_LOOP", { 0, 1, 1 } },
    { "AMS_CAP_DRYER_SPOOL_ROTATION", { 0, 1, 0 } },
    { "AMS_CAP_DRYER_REQUIRES_UNLOADED", { 0, 1, 0 } },
    { "AMS_DRYER_ZONES", { 0, 1, 1 } },
    { "AMS_DRYER_INDEPENDENT_ZONES", { 0, 0, 0 } },
    { "AMS_VENT_ACTUATORS", { 0, 2, 2 } },
    { "AMS_RFID_READERS", { 2, 4, 1 } },
};

/* the commands a model publishes: every one of the table above, less a dryer's for a unit without one */
static bool ks_oams_publishes(int model, const char *format)
{
    bool dryer = model != OAMS_AMS1;

    if (!strncmp(format, "ams_ht_dryer_start", 18) || !strncmp(format, "ams_ht_dryer_stop", 17) ||
        !strncmp(format, "ams_dryer_vent_tuning", 21) || !strncmp(format, "ams_ht_get_dryer_status", 23)) {
        return dryer;
    }
    if (!strncmp(format, "ams_ht_get_board_sensor_status", 30)) {
        return model == OAMS_HT;
    }
    return true;
}

typedef struct KsOamsText {
    char *p;
    size_t n, cap;
} KsOamsText;

static void __attribute__((format(printf, 2, 3))) ks_oams_put(KsOamsText *t, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (t->n + n + 1 > t->cap) {
        t->cap = (t->n + n + 1) * 2;
        t->p = realloc(t->p, t->cap);
    }
    va_start(ap, fmt);
    vsnprintf(t->p + t->n, n + 1, fmt, ap);
    va_end(ap);
    t->n += n;
}

static void ks_oams_json(KsOamsText *j, const char *name, int id, bool *first)
{
    ks_oams_put(j, "%s\"%s\":%d", *first ? "" : ",", name, id);
    *first = false;
}

/*
 * The JSON dictionary of an AMS of this model ("ams1", "ams2" or "ams_ht"): Klipper's own commands that
 * a bridge's unit has, this family's, the responses and the constants.  identify_response is 0 and identify
 * 1, as in every Klipper dictionary (OpenAMS's installer counts on it).  NULL: no such model.  free() it.
 */
static char *ks_oams_dictionary(const char *family, const char *version)
{
    static const char *const klipper[] = {
        "identify offset=%u count=%c", "get_uptime", "get_clock", "get_config", "allocate_oids count=%c", "finalize_config crc=%u",
        "clear_shutdown", "emergency_stop", "reset", "debug_nop", "debug_ping data=%*s", NULL
    };
    static const KsRsp *const klipper_rsps[] = {
        KR_UPTIME, KR_CLOCK, KR_CONFIG, KR_PONG, KR_SHUTDOWN, KR_IS_SHUTDOWN, KR_STATS, NULL
    };
    static const char *const strings[] = {
        "Host communication lost", "Command request", "Invalid command", "Command parser error", "Shutdown cleared when not shutdown",
        "oids already allocated", "Already finalized", "Can't assign oid", "Invalid oid type", "Timer too close", NULL
    };
    int model = !strcmp(family, "ams1") ? OAMS_AMS1 : !strcmp(family, "ams2") ? OAMS_AMS2 : !strcmp(family, "ams_ht") ? OAMS_HT : 0;
    KsOamsText t = { NULL, 0, 0 }, *j = &t;
    bool first = true;
    int id = 2, i;
    const KsCmd *c;
    KsRsp *const *r;

    if (!model) {
        return NULL;
    }
    ks_oams_put(j, "{\"commands\":{");
    ks_oams_json(j, klipper[0], 1, &first);
    for (i = 1; klipper[i]; i++) {
        ks_oams_json(j, klipper[i], id++, &first);
    }
    for (c = ks_oams_cmds; c->format; c++) {
        if (ks_oams_publishes(model, c->format)) {
            ks_oams_json(j, c->format, id++, &first);
        }
    }
    ks_oams_put(j, "},\"responses\":{");
    first = true;
    ks_oams_json(j, KR_IDENTIFY->format, 0, &first);
    for (i = 0; klipper_rsps[i]; i++) {
        ks_oams_json(j, klipper_rsps[i]->format, id++, &first);
    }
    for (r = ks_oams_rsps; *r; r++) {
        bool board = *r == KR_OAMS_BOARD, dryer = *r == KR_OAMS_DRYER || *r == KR_OAMS_DRYER_RESULT;

        if ((!board || model == OAMS_HT) && (!dryer || model != OAMS_AMS1 || *r == KR_OAMS_DRYER_RESULT)) {
            ks_oams_json(j, (*r)->format, id++, &first);
        }
    }
    ks_oams_put(j, "},\"output\":{},\"config\":{");
    ks_oams_put(j, "\"MCU\":\"cortex-bridge\",\"BOARD_NAME\":\"%s\",\"AMS_FAMILY\":\"%s\",\"MCU_VERSION\":\"lab\","
                              "\"BUILD_VERSION\":\"%s\"",
                           model == OAMS_HT ? "ams-ht" : family, family, version);
    for (i = 0; i < (int)(sizeof(ks_oams_consts) / sizeof(ks_oams_consts[0])); i++) {
        int v = ks_oams_consts[i].value[model - 1];

        if (v != KS_OAMS_NO) {
            ks_oams_put(j, ",\"%s\":%d", ks_oams_consts[i].name, v);
        }
    }
    ks_oams_put(j, "},\"enumerations\":{\"static_string_id\":{");
    for (i = 0; strings[i]; i++) {
        ks_oams_put(j, "%s\"%s\":%d", i ? "," : "", strings[i], i + 2);
    }
    ks_oams_put(j, "}},\"version\":\"%s\",\"build_versions\":\"scribbler's simulated Cortex Bridge (lab image)\","
                              "\"app\":\"Klipper\"}", version);
    return t.p;
}
