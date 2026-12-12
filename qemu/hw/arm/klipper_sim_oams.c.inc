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
 * What is modelled:
 *   - the session: armed at finalize_config, any inbound command keeps the host watchdog fed; it
 *     fires after HOST_WATCHDOG_MS without one: the pending operation ends SESSION_LOST, the
 *     unit latches host_communication_lost and shuts down (only FIRMWARE_RESTART, or the
 *     bridge's config_reset and a new configuration, recovers it);
 *   - admission (configured, watchdog armed, not shut down, the AMS reachable), and exactly one
 *     terminal status per accepted generation, after motion stopped; busy and refusals at once;
 *   - the filament: each AMS's bays and hub on the path the bridge's units share (filament_path.c.inc:
 *     the AMS's tube to the splitter, Bambu's buffer before the head, the head's gears, cutter and
 *     nozzle; ks_oams_step()).  A load feeds at full speed until the buffer starts to compress, then
 *     slowly, and holds once it is nearly full: it ends when the host confirms arrival (success, the
 *     distance fed), with FEED_OVERRUN at the bridge's limit (ptfe length + 200 mm), FEED_STALLED when
 *     nothing moves, or ARRIVAL_ACK_TIMEOUT; a failed or cancelled load and a calibration rewind to the
 *     bay first.  An unload pulls back to the bay (RETRACT_TIMEOUT when the extruder's gears hold it).
 *     The follower keeps the buffer near its middle while the extruder draws.  The odometer counts
 *     what leaves the AMS (1.14 clicks a mm); a spool's amount goes down by it and runs out;
 *   - telemetry (stats several times a second, the current once a second, the polled board,
 *     domain, dryer and environment statuses), identity, link status;
 *   - tags as the AMS's decoded summary (ams_tray_info), reads (2 s), the stored setting of a
 *     bay (ams_set_tray_info, its two results);
 *   - the air inside (ks_oams_air()): the room's around it, which an AMS 1 only follows; a dryer's
 *     heater and chamber (first order: 70 C above the room at full power, 5 min to most of it), its
 *     fan, its vents (open near the target, closed while heating up and for the sealed cooldown),
 *     the absolute humidity falling towards 2 g/m3 while the vents are open and drifting back to
 *     the room's over hours after; the states preheat, timed, hold, cooldown and their time; faults
 *     the person makes (heater overheating, fan stalled; a door open withholds the heat) latched
 *     until cleared, and the fault clear;
 * The bays (spools, tags) come from the person at the printer (ks_oams_bay()).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "filament_path.c.inc"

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
enum { OAMS_F_NONE = 0, OAMS_F_HEATER_OVERTEMP = 3, OAMS_F_FAN_STALLED = 7, OAMS_F_HOST_LOST = 17, OAMS_F_BUFFER_INVALID = 19,
       OAMS_F_STARVED = 21, OAMS_F_FOLLOWER_STALLED = 22, OAMS_F_LANE_OBSTRUCTED = 25 };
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
#define OAMS_SLOW_MM_S          30.0            /* chosen: the feed once the buffer starts to compress */
#define OAMS_SLOW_FPS           0.55            /* chosen: ... from this reading of the buffer on */
#define OAMS_HOLD_FPS           0.9             /* chosen: a load stands at this reading, waiting for the host's arrival */
#define OAMS_STALL_MS           2000            /* chosen: a motor that turns this long with nothing moving has stalled */
#define OAMS_ARRIVAL_WAIT_MS    10000           /* chosen: a load standing at the buffer this long without the arrival */
#define OAMS_FOLLOW_FPS         0.5             /* chosen: what the follower keeps the buffer at */
#define OAMS_FOLLOW_GAIN        2000.0          /* chosen: mm/s of feed for the whole of the buffer's reading below that */
#define OAMS_SPOOL_MM           330000.0        /* a full 1 kg spool of 1.75 mm PLA: 330 m (chosen for every spool) */
#define OAMS_WRITE_TICKS        2               /* a stored setting written: 0.2 s (chosen) */
#define OAMS_STARVE_MM          200.0           /* chosen: a follower left on this far after its spool's tail passed the hub
                                                   is starved (OpenAMS stops it 60 mm after the hub's sensor clears) */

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
    double left_mm, total_mm;           /* ... in mm of filament */
    bool jam;                           /* stuck in the AMS: no motor moves it (the person's amsNx=jam) */
    bool clog;                          /* blocked past the buffer, before the gears (amsNx=clog) */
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
    double limit;                       /* clicks: past this without the arrival, the bridge's overrun */
    bool arrived, rewinding;
    int result, value;                  /* a failed or calibrating op's outcome, sent once rewound */
    uint32_t ptfe;                      /* config_oams_ptfe: clicks */
    int loaded;                         /* the bay whose filament is out to the head, -1 none */
    bool follower;
    bool starving;                      /* the follower is on, its filament's tail past the hub: */
    double starved_mm;                  /* ... mm the extruder has drawn since (past OAMS_STARVE_MM: follower_starved) */
    uint32_t encoder;
    float fps;                          /* the relayed buffer (0..1): the bridge's, set from outside */
    /* the filament (ks_oams_step(); the bridge's path, NULL: none) */
    FpPaths *fp;
    FpFil fil;                          /* the bay's filament beyond the hub */
    double odo;                         /* mm the odometer has counted: what left the AMS, less what came back */
    double op_odo;                      /* ... when the operation in flight began */
    double motor;                       /* mm/s the hub's motor turns at now (< 0 pulls back) */
    uint64_t moved_at;                  /* when the filament last moved (the unit's clock) */
    uint64_t hold_at;                   /* when a load came to stand at the buffer (0: it does not) */
    unsigned changed;                   /* bays whose report changed in the motion, to send (a bit each) */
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
    /* the air: the room's around it, and inside it (ks_oams_air()) */
    double room_c, room_rh;
    double chamber_c, heater_c, ah;     /* inside: degrees C, the absolute humidity in g/m3 */
    double heater_p;                    /* the heater's power, 0..1 */
    int vent;                           /* 1 closed, 2 open */
    bool dried;                         /* it dried: the room's moisture comes back in slowly */
    bool rotate;                        /* the spools turn while it dries (the AMS 2 Pro) */
    bool door_closed;
    bool heater_hot, fan_stalled;       /* the person's faults: the heater overheats, the fan stands */
    bool buffer_stuck;                  /* the person's: Bambu's buffer stuck where it is (the bridge's) */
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
        hub[i] = s->fil.out == i && s->fil.tip > 0 && !(s->fil.ended && s->fil.tail >= 0);
    }
    KS_SEND(k, KR_OAMS_STATS, ks_oams_float(s->fps), hub[0], hub[1], hub[2], hub[3], f1s[0], f1s[1], f1s[2], f1s[3], s->encoder);
}

/* the clicks fed since the operation in flight began */
static double ks_oams_fed(const KsOams *s)
{
    return (s->odo - s->op_odo) * OAMS_CLICKS_PER_MM;
}

/* a load or calibration fails (or is cancelled): the filament goes back to the bay first, then the terminal */
static void ks_oams_rewind(KsOams *s, int result, int value)
{
    s->result = result;
    s->value = value;
    s->rewinding = true;
    s->hold_at = 0;
}

/* how the operation in flight goes, looked at in the unit's loop after the filament moved */
static void ks_oams_motion(KSim *k)
{
    KsOams *s = KS_OAMS(k);
    /* (the motion may have been reckoned a little ahead of this tick: cb_world()) */
    uint64_t still = k->now > s->moved_at ? k->now - s->moved_at : 0, ms = (uint64_t)k->freq / 1000;

    if (!s->op) {
        /* the follower: the buffer reads nothing it can trust, or the filament does not move (a spool that ran out:
         * ks_oams_step(), once its tail has passed the hub) */
        if (s->follower && s->loaded >= 0) {
            if (s->buffer_stuck) {
                s->motion_fault = OAMS_F_BUFFER_INVALID;
                s->follower = false;
            } else if (s->motor > 0 && still > OAMS_STALL_MS * ms && !s->motion_fault) {
                s->motion_fault = OAMS_F_FOLLOWER_STALLED;
            }
        }
        return;
    }
    if (s->rewinding || s->action == OAMS_ST_UNLOADING) {
        if (s->fil.out < 0 || s->fil.out != s->op_bay) {
            /* back behind the hub: parked in its bay */
            if (s->action == OAMS_ST_UNLOADING) {
                s->loaded = -1;
                ks_oams_finish(k, OAMS_OK, 0);
            } else {
                ks_oams_finish(k, s->result, s->value);
            }
        } else if (still > OAMS_STALL_MS * ms) {
            /* the extruder's gears (or a jam) hold it */
            if (s->action == OAMS_ST_UNLOADING) {
                ks_oams_finish(k, OAMS_TIMEOUT, OAMS_R_RETRACT_TIMEOUT);
            } else {
                ks_oams_finish(k, s->result, s->value);
            }
        }
        return;
    }
    if (ks_oams_fed(s) > s->limit + OAMS_OVERRUN_MM * OAMS_CLICKS_PER_MM) {
        /* the bridge's rule: past the path's length by 200 mm without the arrival - stopped and pulled back to park */
        ks_oams_rewind(s, OAMS_TIMEOUT, OAMS_R_FEED_OVERRUN);
    } else if (s->hold_at && k->now > s->hold_at && k->now - s->hold_at > OAMS_ARRIVAL_WAIT_MS * ms) {
        ks_oams_rewind(s, OAMS_TIMEOUT, OAMS_R_ARRIVAL_ACK_TIMEOUT);
    } else if (!s->hold_at && still > OAMS_STALL_MS * ms) {
        ks_oams_rewind(s, OAMS_TIMEOUT, OAMS_R_FEED_STALLED);
        s->motion_fault = OAMS_F_LANE_OBSTRUCTED;
    }
}

/* water in saturated air at `c` degrees, g/m3 (Magnus) */
static double ks_oams_ah_sat(double c)
{
    return 216.7 * 6.112 * exp(17.62 * c / (243.12 + c)) / (273.15 + c);
}

static double ks_oams_rh(const KsOams *s)
{
    double rh = 100 * s->ah / ks_oams_ah_sat(s->chamber_c);

    return rh < 0 ? 0 : rh > 100 ? 100 : rh;
}

#define OAMS_HEAT_RISE      70.0            /* chosen: degrees above the room at full power */
#define OAMS_HEAT_TAU       300.0           /* chosen: s, the chamber's time constant */
#define OAMS_DRY_FLOOR      2.0             /* chosen: g/m3 the air inside tends to with the vents open */
#define OAMS_DRY_TAU        900.0           /* chosen: s, ... how fast */
#define OAMS_SEEP_TAU       10800.0         /* chosen: s, the room's moisture back in after a dry */
#define OAMS_ROOM_TAU       600.0           /* chosen: s, the inside following the room otherwise */

/*
 * The air inside the unit over `dt` s: the dryer's heater, chamber, vents and humidity, and its states
 * (preheat until near the target, then the timed dry, then hold or the sealed cooldown).
 */
static void ks_oams_air(KsOams *s, double dt)
{
    double target = s->dryer_target / 100.0, room_ah = s->room_rh / 100 * ks_oams_ah_sat(s->room_c), goal, tau;
    bool on;

    if (!ks_oams_dryer(s)) {
        s->chamber_c += dt / OAMS_ROOM_TAU * (s->room_c - s->chamber_c);
        s->ah += dt / OAMS_ROOM_TAU * (room_ah - s->ah);
        return;
    }
    on = s->dryer_state == OAMS_D_PREHEAT || s->dryer_state == OAMS_D_TIMED || s->dryer_state == OAMS_D_HOLD;
    if (on && (s->heater_hot || s->fan_stalled)) {
        s->dryer_fault = s->heater_hot ? OAMS_F_HEATER_OVERTEMP : OAMS_F_FAN_STALLED;
        s->dryer_state = OAMS_D_FAULT;
        on = false;
    }
    if (on && s->door_closed) {
        double p = (target - s->room_c) / OAMS_HEAT_RISE + (target - s->chamber_c) / 3;

        s->heater_p = p < 0 ? 0 : p > 1 ? 1 : p;
    } else {
        s->heater_p = 0;
    }
    s->chamber_c += dt / OAMS_HEAT_TAU * (s->room_c + OAMS_HEAT_RISE * s->heater_p - s->chamber_c);
    s->heater_c = s->heater_hot ? 135 : s->chamber_c + 45 * s->heater_p;
    s->vent = on && s->dryer_state != OAMS_D_PREHEAT && s->chamber_c >= target - 3 ? 2 : 1;
    if (on && s->vent == 2) {
        goal = OAMS_DRY_FLOOR;
        tau = OAMS_DRY_TAU;
        s->dried = true;
    } else if (on || s->dryer_state == OAMS_D_COOLDOWN || s->dried) {
        goal = room_ah;                 /* sealed: the room's moisture seeps back in */
        tau = OAMS_SEEP_TAU;
    } else {
        goal = room_ah;
        tau = OAMS_ROOM_TAU;
    }
    s->ah += dt / tau * (goal - s->ah);
    if (s->dried && !on && fabs(s->ah - room_ah) < 0.1) {
        s->dried = false;
    }
    switch (s->dryer_state) {
    case OAMS_D_PREHEAT:
        if (s->chamber_c >= target - 2) {
            s->dryer_state = OAMS_D_TIMED;
        }
        break;
    case OAMS_D_TIMED:
        s->dryer_left_s = s->dryer_left_s > dt ? s->dryer_left_s - (uint32_t)dt : 0;
        if (!s->dryer_left_s) {
            s->dryer_state = s->dryer_hold ? OAMS_D_HOLD : OAMS_D_COOLDOWN;
        }
        break;
    case OAMS_D_COOLDOWN:
        if (s->chamber_c < s->room_c + 5) {
            s->dryer_state = OAMS_D_OFF;
        }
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

        if (s->changed >> b & 1) {
            s->changed &= ~(1u << b);
            ks_oams_tray_changed(k, b);
        }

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
    if (s->ticks % 10 == 0) {
        ks_oams_air(s, 1);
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
    s->room_rh = 40;                    /* a room's air: 40 %, 22 C (chosen) */
    s->room_c = s->chamber_c = s->heater_c = 22;
    s->ah = s->room_rh / 100 * ks_oams_ah_sat(s->room_c);
    s->vent = 1;
    s->door_closed = true;
    s->fps = 0.5f;                      /* the buffer at rest */
    for (b = 0; b < 4; b++) {
        s->bay[b].percent = 100;
        s->bay[b].total_mm = s->bay[b].left_mm = OAMS_SPOOL_MM;
    }
    s->fil.out = -1;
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
    } else if (s->fil.out >= 0 && s->fil.out != bay) {
        ks_oams_status(k, action, OAMS_BUSY, OAMS_R_NONE, gen);        /* another bay's filament is beyond the hub */
    } else if (!s->bay[bay].present) {
        ks_oams_status(k, action, OAMS_NO_SPOOL, OAMS_R_NO_SPOOL, gen);
    } else if (action == OAMS_ST_LOADING && !clicks) {
        ks_oams_status(k, action, OAMS_UNCALIBRATED, OAMS_R_NONE, gen);
    } else {
        s->op = true;
        s->action = action;
        s->op_bay = bay;
        s->op_gen = gen;
        s->arrived = s->rewinding = false;
        s->limit = action == OAMS_ST_CALIBRATING ? max_clicks : clicks;
        s->follower = false;
        s->op_odo = s->odo;
        s->moved_at = k->now;
        s->hold_at = 0;
        if (s->fil.out < 0) {
            s->fil.out = bay;
            s->fil.tip = s->fil.buf = 0;
            s->fil.ended = false;
        }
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
        s->follower = true;             /* the AMS follows the extruder from here */
        ks_oams_finish(k, OAMS_OK, (uint32_t)(ks_oams_fed(s) + 0.5));
    } else {
        ks_oams_rewind(s, OAMS_OK, (uint32_t)(ks_oams_fed(s) + 0.5));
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
        s->op_odo = s->odo;
        s->moved_at = k->now;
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
        ks_oams_rewind(s, OAMS_CANCELLED, OAMS_R_NONE);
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
    bool here = s->bay[0].present, hub = s->fil.out == 0 && s->fil.tip > 0;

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
    bool fan = s->dryer_state != OAMS_D_OFF && s->dryer_state != OAMS_D_FAULT;
    int rpm = fan && !s->fan_stalled ? 2400 : 0;

    KS_SEND(k, KR_OAMS_DRYER, s->dryer_state, s->dryer_fault, s->dryer_target, (int16_t)lround(s->heater_c * 100),
            (int16_t)lround(s->chamber_c * 100), (uint32_t)lround(s->ah * 1000), s->dryer_left_s, (int)lround(s->heater_p * 1000),
            fan ? 600 : 0, rpm, fan ? 600 : 0, s->vent, 0, s->door_closed);
}

static void ks_oams_environment(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);

    KS_SEND(k, KR_OAMS_ENV, (int)lround(ks_oams_rh(s) * 100), (int16_t)lround(s->chamber_c * 100), 1);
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
        s->rotate = rotate;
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

/* not a force-clear: a fault whose cause is still there stays (C1 6.3) */
static void ks_oams_clear_fault(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsOams *s = KS_OAMS(k);

    ks_oams_sync(k);
    if (k->shutdown || !s->reachable) {
        KS_SEND(k, KR_OAMS_DRYER_RESULT, OAMS_REQ_FAULTED);
        return;
    }
    s->motion_fault = 0;
    if (!s->heater_hot && !s->fan_stalled) {
        s->dryer_fault = 0;
        if (s->dryer_state == OAMS_D_FAULT) {
            s->dryer_state = OAMS_D_OFF;
        }
    }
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

/*
 * The AMS's link to the bridge (C1 7.2, AMS_CAP_LINK_STATUS): pushed on every change.  Unreachable, its
 * operation in flight fails (UNIT_SILENT) and the follower stops.
 */
static void ks_oams_set_link(KSim *k, bool reachable)
{
    KsOams *s = KS_OAMS(k);

    if (s->reachable != reachable) {
        s->reachable = reachable;
        if (!reachable) {
            s->follower = false;
            if (s->op) {
                ks_oams_finish(k, OAMS_ERR, OAMS_R_UNIT_SILENT);
            }
        }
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
        y->left_mm = y->total_mm * percent / 100;
    }
    y->percent = percent;
    if (!present && s->fil.out == b && !s->fil.ended && s->fp) {
        if (s->fil.tip < fp_tube(s->fp, &s->fil) - s->fp->joint) {
            s->fil.out = -1;            /* pulled out with it: it was not far in the tube */
            s->fil.tip = 0;
        } else {
            fp_ends(s->fp, &s->fil);    /* the rest stays in the tube, as a cut-off piece */
        }
    }
    if (present && (!was || y->state != OAMS_T_READING)) {
        y->reading = OAMS_READ_TICKS;   /* the AMS turns the spool past its reader */
    } else if (!present) {
        y->reading = 0;
    }
    ks_oams_tray_changed(k, b);
}

/* the person's amsNx=empty: the spool runs out now; its end is released where the filament is */
static void ks_oams_run_out(KSim *k, int b)
{
    KsOams *s = KS_OAMS(k);

    if (b < 0 || b >= s->bays || !s->bay[b].present) {
        return;
    }
    s->bay[b].left_mm = 0;
    s->bay[b].percent = 0;
    s->bay[b].present = false;
    s->bay[b].reading = 0;
    if (s->fil.out == b && s->fp) {
        fp_ends(s->fp, &s->fil);
    }
    ks_oams_tray_changed(k, b);
}

/*
 * What the hub's motor does now, mm/s (< 0 pulls back): a load at full speed until Bambu's buffer starts
 * to compress, then slowly, standing once it is nearly full (waiting for the host's arrival); a rewind or
 * an unload pulls back; the follower feeds what keeps the buffer near its middle.
 */
static double ks_oams_drive(KsOams *s, uint64_t now)
{
    if (s->fil.out < 0 || (s->fil.ended && s->fil.tail >= 0)) {
        s->hold_at = 0;
        return 0;
    }
    if (s->op && (s->rewinding || s->action == OAMS_ST_UNLOADING)) {
        return -OAMS_RETRACT_MM_S;
    }
    if (s->op) {
        bool through = fp_through_xbuf(s->fp, &s->fil);     /* (the buffer's reading is this filament's only once it is in it) */

        if (through && s->fps >= OAMS_HOLD_FPS) {
            if (!s->hold_at) {
                s->hold_at = now ? now : 1;
            }
            return 0;
        }
        s->hold_at = 0;
        return through && s->fps > OAMS_SLOW_FPS ? OAMS_SLOW_MM_S : OAMS_FEED_MM_S;
    }
    if (s->follower && s->loaded == s->fil.out && s->fps < OAMS_FOLLOW_FPS) {
        double v = (OAMS_FOLLOW_FPS - s->fps) * OAMS_FOLLOW_GAIN;

        return v < OAMS_FEED_MM_S ? v : OAMS_FEED_MM_S;
    }
    return 0;
}

/*
 * The AMS's filament for `dt` s while the head's extruder turns by `de` mm (the bridge steps every unit of
 * its path together, in short slices: cortex_bridge.c.inc cb_world()), at `clock` (the unit's).  The
 * odometer and the spool count what left the AMS; a spool whose end goes through the bay's inlet has run
 * out (its sensor clears).  Without power (`powered` false) the motors stand; the extruder still moves
 * what is in its gears.
 */
static void ks_oams_step(KSim *k, uint64_t clock, double dt, double de, bool powered)
{
    KsOams *s = KS_OAMS(k);
    FpFil *f = &s->fil;
    double v, feed, moved;
    bool jam;
    int b = f->out;

    if (!s->fp || b < 0) {
        s->motor = 0;
        if (s->starving && s->follower && de > 0 && (s->starved_mm += de) > OAMS_STARVE_MM && !s->motion_fault) {
            s->motion_fault = OAMS_F_STARVED;
            s->follower = false;
        }
        if (!s->follower) {
            s->starving = false;
        }
        return;
    }
    v = powered && !k->shutdown ? ks_oams_drive(s, clock) : 0;
    s->motor = v;
    f->hub = v > 0 ? 1 : v < 0 ? -1 : 0;
    jam = !f->ended && s->bay[b].jam;
    feed = jam || (f->ended && f->tail >= 0) ? 0 : v * dt;
    moved = fp_move(s->fp, f, feed, de, jam, s->bay[b].clog ? fp_tube(s->fp, f) - s->fp->xbuf_at + 10 : 1e9);
    if (moved > 1e-6 || moved < -1e-6) {
        KsOamsBay *y = &s->bay[b];

        s->odo += moved;
        s->encoder = (uint32_t)(int64_t)(s->odo * OAMS_CLICKS_PER_MM);
        s->moved_at = clock;
        y->left_mm -= moved;
        if (y->left_mm > y->total_mm) {
            y->left_mm = y->total_mm;
        }
        y->percent = (int)(y->left_mm * 100 / y->total_mm + 0.99);
        if (y->left_mm <= 0 && y->present && moved > 0) {
            y->left_mm = 0;
            y->percent = 0;
            y->present = false;                 /* the spool's end has gone through the bay's inlet */
            s->changed |= 1u << b;
            fp_ends(s->fp, f);
        }
    } else if (!f->hub) {
        s->moved_at = clock;                    /* (a motor that stands is not stalling; one that turns and moves nothing is) */
    }
    if (fp_detach(s->fp, f)) {
        /* its tail is past the hub (the hub's sensor clears): nothing of it is the unit's now, and nothing for the
         * follower to feed - the host stops it (OpenAMS's run-out does, and coasts the rest out of the tube);
         * one left on is starved a little later */
        s->loaded = -1;
        s->starving = s->follower;
        s->starved_mm = 0;
    }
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
