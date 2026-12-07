/*
 * Faults on the simulated printer's parts (F3, fault injection): what the World carries of them,
 * and the arithmetic of each, apart from the emulator (a test of its own: fault_rules_test.c).
 *
 * A fault is a rule in the World, set by the machine's "control" property (the word
 * "faultN=kind=...,part=...", printer_faults.c.inc) and read by every chip's emulator where the
 * part it is about is: a thermistor's reading, a heater's power, an end switch or a driver's
 * DIAG line, a probe, a motor's steps, a filament switch, the extruder.  Klipper and the maker's
 * programs find out the way they would on a real printer, by those sensors; nothing here talks
 * to them.  A rule is in force from 'from' (the printer's own time, QEMU_CLOCK_VIRTUAL, which all
 * of its emulators share) until 'until' (0: until it is cleared), or - armed for a height -
 * from the moment the nozzle first rises past at_z; "comes and goes" (on_ms of every every_ms) at
 * places in each period drawn from its seed, so that a run repeats.  Nothing clears a rule but
 * the word "faultN=clear" (or "faults=clear"), its own 'until', and the printer switched off.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef FAULT_RULES_H
#define FAULT_RULES_H

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#define NFAULT          16
#define FAULT_ARMED     INT64_MAX       /* 'from' of a rule waiting for its height */
#define FAULT_ADC_FULL  4095            /* a 12-bit converter's full scale: what an open thermistor reads (the pull-up alone) */

enum {
    FK_NONE,
    FK_THERM_OPEN,          /* the thermistor's wire broken or its plug out: full scale */
    FK_THERM_SHORT,         /* its two wires touching: 0 */
    FK_THERM_STUCK,         /* the reading frozen at what it was when the fault came */
    FK_THERM_OFF_BLOCK,     /* it slipped out of the heater block: it reads the air beside it (a: the share of the
                               block's rise over the room it reaches, b: its time constant, s) */
    FK_HEATER_DEAD,         /* the heater does not heat */
    FK_HEATER_WEAK,         /* it heats with a share a (0 to 1) of its power */
    FK_HEATER_STUCK_ON,     /* its switch welded: full power whatever its pin says */
    FK_FAN_HELD,            /* the fan does not turn: no speed signal */
    FK_STOP_PRESSED,        /* the end switch (or the driver's DIAG line, sensorless) says "pressed" all the time */
    FK_STOP_NEVER,          /* ... never */
    FK_PROBE_PRESSED,       /* the probe says "triggered" all the time */
    FK_PROBE_NEVER,         /* ... never */
    FK_MOTOR_SKIP,          /* the motor loses a mm of its travel once, all at once (a layer shift) */
    FK_MOTOR_SLIP,          /* the belt slips: a share a of the steps made above an acceleration b (mm/s^2) is
                               lost, in whole teeth (2 mm) */
    FK_FILAMENT_OUT,        /* the filament switch says "nothing in it" (the switch alone) */
    FK_FILAMENT_RUNOUT,     /* the spool ran out: the switch says so now, and once the tail has gone a mm further
                               the extruder pushes nothing */
    FK_NOZZLE_CLOG,         /* the extruder turns, nothing comes out */
    FK_N
};

static const char *const fault_kind_name[FK_N] = {
    "", "thermistor_open", "thermistor_short", "thermistor_stuck", "thermistor_off_block",
    "heater_dead", "heater_weak", "heater_stuck_on", "fan_held",
    "stop_pressed", "stop_never", "probe_pressed", "probe_never",
    "motor_skip", "motor_slip", "filament_out", "filament_runout", "nozzle_clog",
};

typedef struct FaultRule {
    int32_t kind;           /* FK_...; FK_NONE: the place is free */
    int32_t part;           /* which one: a heater's slot (0 the hot end, 1 the bed, 2.. further hot ends, then the
                               further heaters), an axis (0 X .. 3 E), a fan's or a filament switch's number */
    double a, b;            /* the kind's numbers (above) */
    int64_t from, until;    /* in force from, until (ns of the printer's time; until 0: until cleared) */
    int64_t span;           /* armed: for how long once it fires (ns; 0: until cleared) */
    double at_z;            /* armed: the height (mm) the nozzle first rises past */
    int32_t side;           /* ... the nozzle was below it (-1), at or above (1), not looked yet (0) */
    int32_t on_ms, every_ms;    /* comes and goes: on for on_ms in every every_ms; every_ms 0: all the time */
    uint32_t seed;
    int32_t id;             /* the host's number for it (faults.rs) */
    int64_t fired_at;       /* an armed rule: when it fired (0: not yet) */
    /* what the emulator that acts on it keeps */
    int64_t left;           /* skip: microsteps still to lose; runout: E microsteps until the tail is past the gears (-1: not yet
                               worked out) */
    int64_t lost;           /* microsteps lost (skip, slip) */
    double held;            /* stuck: the reading held (-1: not taken yet); off the block: the sensor's own temperature (-1000:
                               not yet) */
    int64_t held_at;        /* off the block: the printer's time of 'held' */
    double debt;            /* slip: microsteps owed to the slip, not yet a whole tooth */
} FaultRule;

typedef struct FaultWorld {
    uint32_t gen;           /* goes up at each change: every emulator looks at the rules again */
    uint32_t count;         /* rules set (kind not FK_NONE): none, and the emulator looks no further */
    FaultRule rule[NFAULT];
} FaultWorld;

static inline int fault_kind_of(const char *name)
{
    int k;

    for (k = 1; k < FK_N; k++) {
        if (!strcmp(name, fault_kind_name[k])) {
            return k;
        }
    }
    return FK_NONE;
}

static inline bool fault_is_thermistor(int kind)
{
    return kind >= FK_THERM_OPEN && kind <= FK_THERM_OFF_BLOCK;
}

static inline bool fault_is_heater(int kind)
{
    return kind >= FK_HEATER_DEAD && kind <= FK_HEATER_STUCK_ON;
}

/* a number from the seed and a period's count: the same for both on every computer (a 64-bit mix, splitmix64's) */
static inline uint64_t fault_mix(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

/* comes and goes: on at now? In each period of every_ms the fault is on for on_ms, from a place in the period drawn from
   the seed and the period's number */
static inline bool fault_burst(uint32_t seed, int32_t on_ms, int32_t every_ms, int64_t now)
{
    int64_t every = (int64_t)every_ms * 1000000, on = (int64_t)on_ms * 1000000, period, at, start;

    if (every_ms <= 0) {
        return true;
    }
    if (on >= every) {
        return true;
    }
    period = now / every;
    at = now - period * every;
    start = (int64_t)(fault_mix(((uint64_t)seed << 32) ^ (uint64_t)period) % (uint64_t)(every - on + 1));
    return at >= start && at < start + on;
}

/* the rule acts at now (the printer's time, ns) */
static inline bool fault_on(const FaultRule *r, int64_t now)
{
    if (r->kind == FK_NONE || r->from == FAULT_ARMED || now < r->from || (r->until && now >= r->until)) {
        return false;
    }
    return fault_burst(r->seed, r->on_ms, r->every_ms, now - r->from);
}

/* the rule waits for its height */
static inline bool fault_armed(const FaultRule *r)
{
    return r->kind != FK_NONE && r->from == FAULT_ARMED;
}

/* the nozzle is at z: fire an armed rule that it has just risen past (from below); true if it fired */
static inline bool fault_z_passed(FaultRule *r, double z, int64_t now)
{
    int side;

    if (!fault_armed(r)) {
        return false;
    }
    side = z >= r->at_z ? 1 : -1;
    if (r->side < 0 && side > 0) {
        r->from = now;
        r->until = r->span ? now + r->span : 0;
        r->fired_at = now;
        r->side = side;
        return true;
    }
    r->side = side;
    return false;
}

/*
 * The control word's value: "kind=thermistor_short,part=0,a=0.5,b=20,delay_ms=30000,for_ms=10000,z=2.4,on_ms=200,
 * every_ms=5000,seed=7,id=3" - kind and part needed, the rest as wanted.  now: the printer's time.  Returns false
 * with the reason in why.
 */
static inline bool fault_parse(const char *v, FaultRule *r, int64_t now, char *why, size_t why_len)
{
    char buf[512], *item, *next;
    int64_t delay = 0, span = 0;
    bool has_z = false, has_part = false;

    memset(r, 0, sizeof(*r));
    r->held = -1;
    r->left = -1;
    snprintf(buf, sizeof(buf), "%s", v);
    for (item = buf; item; item = next) {
        char *eq;
        const char *val;

        next = strchr(item, ',');
        if (next) {
            *next++ = 0;
        }
        if (!*item) {
            continue;
        }
        eq = strchr(item, '=');
        if (!eq) {
            snprintf(why, why_len, "\"%.80s\": not key=value", item);
            return false;
        }
        *eq = 0;
        val = eq + 1;
        if (!strcmp(item, "kind")) {
            r->kind = fault_kind_of(val);
            if (r->kind == FK_NONE) {
                snprintf(why, why_len, "\"%.80s\" is not a kind of fault", val);
                return false;
            }
        } else if (!strcmp(item, "part")) {
            r->part = atoi(val);
            has_part = true;
        } else if (!strcmp(item, "a")) {
            r->a = strtod(val, NULL);
        } else if (!strcmp(item, "b")) {
            r->b = strtod(val, NULL);
        } else if (!strcmp(item, "delay_ms")) {
            delay = (int64_t)(strtod(val, NULL) * 1e6);
        } else if (!strcmp(item, "for_ms")) {
            span = (int64_t)(strtod(val, NULL) * 1e6);
        } else if (!strcmp(item, "z")) {
            r->at_z = strtod(val, NULL);
            has_z = true;
        } else if (!strcmp(item, "on_ms")) {
            r->on_ms = atoi(val);
        } else if (!strcmp(item, "every_ms")) {
            r->every_ms = atoi(val);
        } else if (!strcmp(item, "seed")) {
            r->seed = (uint32_t)strtoul(val, NULL, 10);
        } else if (!strcmp(item, "id")) {
            r->id = atoi(val);
        } else {
            snprintf(why, why_len, "\"%.80s\" is not a setting of a fault", item);
            return false;
        }
    }
    if (r->kind == FK_NONE || !has_part || r->part < 0 || r->part >= 32) {
        snprintf(why, why_len, "a fault needs kind= and part= (0 to 31)");
        return false;
    }
    if (delay < 0 || span < 0 || r->on_ms < 0 || r->every_ms < 0 || (r->every_ms && r->on_ms <= 0)) {
        snprintf(why, why_len, "times are not negative, and on_ms comes with every_ms");
        return false;
    }
    if (r->kind == FK_HEATER_WEAK && !(r->a >= 0 && r->a <= 1)) {
        snprintf(why, why_len, "heater_weak: a= is the share of its power it still gives, 0 to 1");
        return false;
    }
    if (r->kind == FK_MOTOR_SKIP && !(r->a > 0)) {
        snprintf(why, why_len, "motor_skip: a= is how far the motor falls behind, mm (more than 0)");
        return false;
    }
    if (r->kind == FK_MOTOR_SLIP && !(r->a > 0 && r->a <= 1 && r->b >= 0)) {
        snprintf(why, why_len, "motor_slip: a= the share of steps lost (0 to 1), b= the acceleration it starts at, mm/s^2");
        return false;
    }
    if (r->kind == FK_THERM_OFF_BLOCK) {
        r->a = r->a > 0 && r->a <= 1 ? r->a : 0.6;
        r->b = r->b > 0 ? r->b : 30;
        r->held = -1000;
    }
    if (has_z) {
        r->from = FAULT_ARMED;
        r->span = span;
        r->side = 0;
    } else {
        r->from = now + delay;
        r->until = span ? r->from + span : 0;
    }
    return true;
}

/* what the converter reads of a thermistor with the fault (open, short, stuck); off the block is worked out by the
   emulator from the sensor's own temperature (fault_sensor_temp) */
static inline unsigned fault_reading(FaultRule *r, unsigned raw)
{
    switch (r->kind) {
    case FK_THERM_OPEN:
        return FAULT_ADC_FULL;
    case FK_THERM_SHORT:
        return 0;
    case FK_THERM_STUCK:
        if (r->held < 0) {
            r->held = raw;
        }
        return (unsigned)r->held;
    default:
        return raw;
    }
}

/*
 * A thermistor off the block: it reads the air beside the nozzle, which goes towards the room plus a share a of the
 * block's rise over the room, with a time constant of b seconds.  sensor: its temperature at 'since'; returns it at
 * 'now' (the block's and the room's taken as they are now: the emulator looks often).
 */
static inline double fault_sensor_temp(double sensor, double block, double room, double share, double tau_s, double dt_s)
{
    double toward = room + share * (block - room);

    if (dt_s <= 0) {
        return sensor;
    }
    return toward + (sensor - toward) * exp(-dt_s / tau_s);
}

/* a heater's power with the faults on it: the share of its power it gives (0 to 1), given whether its pin has it on */
static inline double fault_heater_share(int kind, double a, bool pin_on)
{
    switch (kind) {
    case FK_HEATER_DEAD:
        return 0;
    case FK_HEATER_WEAK:
        return pin_on ? a : 0;
    case FK_HEATER_STUCK_ON:
        return 1;
    default:
        return pin_on ? 1 : 0;
    }
}

/*
 * A belt that slips above an acceleration.  The motor's steps one by one (their times), in one direction: the
 * acceleration from the speeds over two windows of FAULT_SLIP_WIN steps each.  Above b (mm/s^2) a share a of the
 * steps is owed; a whole tooth's worth owed is lost at once (fault_slip_step returns the microsteps to lose now).
 */
#define FAULT_SLIP_WIN  32
#define FAULT_TOOTH_MM  2.0

typedef struct FaultSlip {
    int64_t t[2 * FAULT_SLIP_WIN + 1];
    int n, head;
    bool up;
} FaultSlip;

static inline double fault_slip_accel(const FaultSlip *f, double steps_per_mm)
{
    int len = 2 * FAULT_SLIP_WIN + 1;
    int64_t t2, t1, t0;
    double v1, v0;

    if (f->n < len) {
        return 0;
    }
    t2 = f->t[(f->head + len - 1) % len];      /* the newest */
    t1 = f->t[(f->head + FAULT_SLIP_WIN) % len];
    t0 = f->t[f->head % len];                  /* the oldest */
    if (t2 <= t1 || t1 <= t0) {
        return 0;
    }
    v1 = FAULT_SLIP_WIN / steps_per_mm / ((t2 - t1) / 1e9);
    v0 = FAULT_SLIP_WIN / steps_per_mm / ((t1 - t0) / 1e9);
    return fabs(v1 - v0) / ((t2 - t0) / 2e9);
}

static inline int64_t fault_slip_step(FaultSlip *f, FaultRule *r, int64_t now, bool up, double steps_per_mm)
{
    int len = 2 * FAULT_SLIP_WIN + 1;
    int64_t tooth = (int64_t)llround(FAULT_TOOTH_MM * steps_per_mm);

    if (f->n && f->up != up) {
        f->n = 0;                               /* turned round: speeds start again */
    }
    f->up = up;
    if (f->n < len) {
        f->t[(f->head + f->n++) % len] = now;
    } else {
        f->t[f->head] = now;
        f->head = (f->head + 1) % len;
    }
    if (steps_per_mm <= 0 || fault_slip_accel(f, steps_per_mm) <= r->b) {
        return 0;
    }
    r->debt += r->a;
    if (tooth > 0 && r->debt >= tooth) {
        r->debt -= tooth;
        return tooth;
    }
    return 0;
}

#endif
