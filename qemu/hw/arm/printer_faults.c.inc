/*
 * Faults on the simulated printer's parts (F3, fault injection; printer_boards.c includes this).
 *
 * The rules are the World's (fault_rules.h: what each kind does, when it is in force); this is
 * where each emulator acts on them, at the part itself:
 *   thermistor  board_adc_read() -> faults_adc(): open full scale, short 0, stuck the reading it
 *               had, off the block the reading of a sensor that follows the block slowly and
 *               stays cooler (its temperature kept in the rule)
 *   heater      heater_advance_to() -> faults_heater_share(): dead nothing, weak a share of its
 *               power, stuck on full power whatever its pin says - also after Klipper's
 *               shutdown, up to where its losses equal its power (the tick below keeps it going
 *               while nobody reads its thermistor)
 *   end switch  axis_stop_update() -> faults_stop(); sensorless: the DIAG line, driver_stall() and
 *               driver_stall_end() -> faults_diag()
 *   probe       probe_check(), touch_check() -> faults_probe_hit(); strain gauges: gauge_ready()
 *               -> faults_probe_height()
 *   fan         fan_tick() -> faults_fan_held(): no speed signal
 *   motor       axis_move() -> faults_step_lost(): the chip's step does not reach the carriage
 *               (skip: once, a mm; slip: above an acceleration, in whole teeth) - Klipper counted
 *               it; the carriage, the 3D view and the plastic are where it really is
 *   filament    board_look() -> faults_filament_bits(): the switch says "out" (out, runout);
 *               axis_move() of E: a clogged nozzle, or a spool whose tail has passed the gears,
 *               moves no filament however the extruder turns
 * A rule armed for a height fires in the emulator that steps Z (faults_z()), at the step.
 * Nothing here is told to the firmware or changes its files; the rules end only when cleared,
 * at their own end time, or when the printer is switched off (the World is new at each start).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define FAULT_TICK_NS   (100 * SCALE_MS)    /* rules in force: pins and heaters looked at this often */

static struct {
    uint32_t gen_seen;
    bool seen_once;
    QEMUTimer *timer;
    FaultSlip slip[NAXIS];
    bool diag_forced[NDRIVER];
} faults_here;

static int64_t faults_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* the first rule of kinds lo..hi on this part in force now */
static FaultRule *faults_find(BoardState *s, int lo, int hi, int part, int64_t now)
{
    FaultWorld *fw = &s->w->faults;
    int i;

    if (!qatomic_read(&fw->count)) {
        return NULL;
    }
    for (i = 0; i < NFAULT; i++) {
        FaultRule *r = &fw->rule[i];

        if (r->kind >= lo && r->kind <= hi && r->part == part && fault_on(r, now)) {
            return r;
        }
    }
    return NULL;
}

/* the heater of a slot (heater_slot()), NULL: none on this printer */
static Heater *faults_heater(BoardState *s, int slot)
{
    int g = slot - 2 - NHOTEND_MORE;

    if (slot < 0) {
        return NULL;
    }
    if (slot < 2) {
        return heater_at(s, slot);
    }
    if (g < 0) {
        return slot - 2 < s->d->nhotend_more ? heater_at(s, slot) : NULL;
    }
    return s->generic && g < s->d->ngeneric ? &s->generic[g] : NULL;
}

/* an off-the-block sensor's own temperature, brought up to now */
static double faults_sensor(BoardState *s, FaultRule *r, Heater *h, int64_t now)
{
    if (r->held <= -999) {
        r->held = h->temp;                      /* it slipped out at the block's temperature */
        r->held_at = now;
    }
    r->held = fault_sensor_temp(r->held, h->temp, s->room, r->a, r->b, (now - r->held_at) / 1e9);
    r->held_at = MAX(now, r->held_at);
    return r->held;
}

static unsigned faults_adc(BoardState *s, int slot, Heater *h, unsigned raw, bool table)
{
    int64_t now;
    FaultRule *r;

    if (!qatomic_read(&s->w->faults.count)) {
        return raw;
    }
    now = faults_now();
    r = faults_find(s, FK_THERM_OPEN, FK_THERM_OFF_BLOCK, slot, now);
    if (!r) {
        return raw;
    }
    if (r->kind == FK_THERM_OFF_BLOCK) {
        double t = faults_sensor(s, r, h, now);

        return table ? thermistor_reading(h->table, h->pullup, t) : thermistor_adc(t);
    }
    return fault_reading(r, raw);
}

static double faults_heater_share(BoardState *s, int slot, bool pin_on)
{
    FaultRule *r = faults_find(s, FK_HEATER_DEAD, FK_HEATER_STUCK_ON, slot, faults_now());

    return r ? fault_heater_share(r->kind, r->a, pin_on) : pin_on ? 1 : 0;
}

static int faults_stop(BoardState *s, int axis)
{
    FaultRule *r = faults_find(s, FK_STOP_PRESSED, FK_STOP_NEVER, axis, faults_now());

    return !r ? -1 : r->kind == FK_STOP_PRESSED;
}

static int faults_diag(BoardState *s, Driver *d)
{
    int i;

    for (i = 0; i < NAXIS; i++) {
        if (s->axis[i].driver == (int)(d - s->driver)) {
            return faults_stop(s, i);
        }
    }
    return -1;
}

static bool faults_probe_hit(BoardState *s, bool hit)
{
    FaultRule *r = faults_find(s, FK_PROBE_PRESSED, FK_PROBE_NEVER, 0, faults_now());

    return !r ? hit : r->kind == FK_PROBE_PRESSED;
}

static double faults_probe_height(BoardState *s, double height)
{
    FaultRule *r = faults_find(s, FK_PROBE_PRESSED, FK_PROBE_NEVER, 0, faults_now());

    if (!r) {
        return height;
    }
    /* stuck: the gauge feels the nozzle pressed half a millimetre in; never: it feels nothing */
    return r->kind == FK_PROBE_PRESSED ? MIN(height, -0.5) : MAX(height, 1.0);
}

static bool faults_fan_held(BoardState *s, int fan)
{
    return faults_find(s, FK_FAN_HELD, FK_FAN_HELD, fan, faults_now()) != NULL;
}

static int32_t faults_filament_bits(BoardState *s)
{
    int32_t bits = s->w->filament_out;
    int64_t now;
    int i;

    if (!qatomic_read(&s->w->faults.count)) {
        return bits;
    }
    now = faults_now();
    for (i = 0; i < 4; i++) {
        if (faults_find(s, FK_FILAMENT_OUT, FK_FILAMENT_RUNOUT, i, now)) {
            bits |= 1 << i;
        }
    }
    return bits;
}

static bool faults_step_lost(BoardState *s, int axis, bool up)
{
    double spm = s->axis[axis].steps_per_mm;
    int64_t now;
    FaultRule *r;

    if (!qatomic_read(&s->w->faults.count)) {
        return false;
    }
    now = faults_now();
    if (axis == AXIS_E) {
        int i;

        if (up && faults_find(s, FK_NOZZLE_CLOG, FK_NOZZLE_CLOG, 0, now)) {
            return true;                        /* the gears turn on filament that cannot go anywhere */
        }
        for (i = 0; i < 4; i++) {
            r = faults_find(s, FK_FILAMENT_RUNOUT, FK_FILAMENT_RUNOUT, i, now);
            if (!r) {
                continue;
            }
            if (r->left < 0) {
                r->left = llround(MAX(r->a, 0) * spm);  /* the tail has this far to go to the gears */
            }
            if (r->left > 0) {
                r->left -= up;
                return false;
            }
            r->lost++;
            return true;                        /* past the gears: nothing to push */
        }
        return false;
    }
    if (axis > AXIS_Z) {
        return false;
    }
    r = faults_find(s, FK_MOTOR_SKIP, FK_MOTOR_SLIP, axis, now);
    if (!r) {
        return false;
    }
    if (r->kind == FK_MOTOR_SKIP) {
        if (r->left < 0) {
            r->left = llround(r->a * spm);      /* the motor falls behind by this many microsteps, at once */
            if (scribbler_getenv("WIRE_DEBUG")) {
                fprintf(stderr, "fault: axis %d skips %" PRId64 " microsteps at %.3f s\n", axis, r->left, now / 1e9);
            }
        }
        if (r->left > 0) {
            r->left--;
            r->lost++;
            return true;
        }
        return false;
    }
    if (r->left > 0) {
        r->left--;                              /* the rest of a tooth the belt jumped */
        r->lost++;
        return true;
    }
    {
        int64_t n = fault_slip_step(&faults_here.slip[axis], r, now, up, spm);

        if (n > 0) {
            r->left = n - 1;
            r->lost++;
            return true;
        }
    }
    return false;
}

static void faults_notify_all(BoardState *s)
{
    int i;

    for (i = 0; i < s->d->nmcu; i++) {
        board_notify(s, P(i, 'A', 0));
    }
}

static void faults_tick(void *opaque);

/* the pins a rule works, set as the rules say now (and as the parts say where no rule is in force) */
static void faults_apply(BoardState *s)
{
    const BoardDesc *d = s->d;
    int32_t bits;
    int i;

    for (i = 0; i <= AXIS_Z; i++) {
        if (pin_here(s, s->axis[i].step_pin) || pin_here(s, s->axis[i].stop_pin)) {
            axis_stop_update(s, i);
        }
    }
    for (i = 0; i < d->ndriver; i++) {
        Driver *dr = &s->driver[i];
        int f;

        if (!pin_here(s, dr->diag_pin)) {
            continue;
        }
        f = faults_diag(s, dr);
        if (f == 1) {
            pin_set(s, dr->diag_pin, !dr->diag_low);
            faults_here.diag_forced[i] = true;
        } else if (faults_here.diag_forced[i]) {
            faults_here.diag_forced[i] = false;
            if (!dr->stall_timer || !timer_pending(dr->stall_timer)) {
                pin_set(s, dr->diag_pin, dr->diag_low);
            }
        }
    }
    if (pin_here(s, s->axis[AXIS_Z].step_pin)) {
        probe_check(s);
        touch_check(s);
    }
    probe_update(s);
    bits = faults_filament_bits(s);
    for (i = 0; i < 4; i++) {
        pin_set(s, d->held_low[i], bits >> i & 1);
        pin_set(s, d->held_high[i], !(bits >> i & 1));
    }
}

/* while rules are set: heaters with a fault brought up to now (a stuck-on heater heats after Klipper stopped reading it),
   and the pins of rules that start, end or come and go by the clock */
static void faults_tick(void *opaque)
{
    BoardState *s = opaque;
    FaultWorld *fw = &s->w->faults;
    int64_t now = faults_now();
    bool any = false;
    int i;

    for (i = 0; i < NFAULT; i++) {
        FaultRule *r = &fw->rule[i];
        Heater *h;

        if (r->kind == FK_NONE) {
            continue;
        }
        any = true;
        if (fault_is_heater(r->kind) && (h = faults_heater(s, r->part)) && pin_here(s, h->pin)) {
            if (r->part >= 2 + NHOTEND_MORE) {
                generic_advance(s, h);
            } else {
                heater_advance(s, h);
            }
        }
    }
    if (any) {
        faults_apply(s);
        timer_mod(faults_here.timer, now + FAULT_TICK_NS);
    }
}

static void faults_wake(BoardState *s)
{
    if (!faults_here.timer) {
        faults_here.timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, faults_tick, s);
    }
    if (!timer_pending(faults_here.timer)) {
        timer_mod(faults_here.timer, faults_now() + FAULT_TICK_NS);
    }
}

static void faults_look(BoardState *s)
{
    uint32_t gen = qatomic_read(&s->w->faults.gen);

    if (faults_here.seen_once && gen == faults_here.gen_seen) {
        return;
    }
    faults_here.seen_once = true;
    faults_here.gen_seen = gen;
    faults_apply(s);
    if (qatomic_read(&s->w->faults.count)) {
        faults_wake(s);
    }
}

static void faults_z(BoardState *s)
{
    FaultWorld *fw = &s->w->faults;
    double z;
    int64_t now;
    bool fired = false;
    int i;

    if (!qatomic_read(&fw->count)) {
        return;
    }
    z = coordinate(s, AXIS_Z);
    now = faults_now();
    for (i = 0; i < NFAULT; i++) {
        if (fault_z_passed(&fw->rule[i], z, now)) {
            fprintf(stderr, "fault %d (%s) fired at Z %.3f, %.3f s\n", fw->rule[i].id, fault_kind_name[fw->rule[i].kind], z, now / 1e9);
            fired = true;
        }
    }
    if (fired) {
        qatomic_inc(&fw->gen);
        faults_here.gen_seen = fw->gen;
        faults_apply(s);
        faults_wake(s);
        faults_notify_all(s);
    }
}

static void faults_count(FaultWorld *fw)
{
    int i, n = 0;

    for (i = 0; i < NFAULT; i++) {
        n += fw->rule[i].kind != FK_NONE;
    }
    qatomic_set(&fw->count, n);
    qatomic_inc(&fw->gen);
}

static int faults_control(BoardState *s, const char *word, const char *v, Error **errp)
{
    FaultWorld *fw = &s->w->faults;
    int n;

    if (!strcmp(word, "faults")) {
        if (strcmp(v, "clear")) {
            error_setg(errp, "control: faults=clear takes every fault away");
            return -1;
        }
        memset(fw->rule, 0, sizeof(fw->rule));
        faults_count(fw);
        return 1;
    }
    if (strncmp(word, "fault", 5) || !g_ascii_isdigit(word[5])) {
        return 0;
    }
    n = atoi(word + 5);
    if (n < 0 || n >= NFAULT) {
        error_setg(errp, "control: fault0 to fault%d", NFAULT - 1);
        return -1;
    }
    if (!strcmp(v, "clear")) {
        memset(&fw->rule[n], 0, sizeof(fw->rule[n]));
    } else {
        FaultRule r;
        char why[200];

        if (!fault_parse(v, &r, faults_now(), why, sizeof(why))) {
            error_setg(errp, "control: %s: %s", word, why);
            return -1;
        }
        if (r.from == FAULT_ARMED && s->axis[AXIS_Z].steps_per_mm <= 0) {
            error_setg(errp, "control: %s: this printer has no Z to arm a height on", word);
            return -1;
        }
        fw->rule[n] = r;
    }
    faults_count(fw);
    fprintf(stderr, "fault %s: %s\n", word, v);
    return 1;
}

static void faults_status(BoardState *s, GString *o)
{
    FaultWorld *fw = &s->w->faults;
    int64_t now = faults_now();
    int i, n = 0;

    g_string_append_printf(o, ", \"faults\": {\"now_ms\": %.3f, \"rules\": [", now / 1e6);
    for (i = 0; i < NFAULT; i++) {
        FaultRule *r = &fw->rule[i];

        if (r->kind == FK_NONE) {
            continue;
        }
        g_string_append_printf(o, "%s{\"slot\": %d, \"id\": %d, \"kind\": \"%s\", \"part\": %d, \"on\": %s, \"armed\": %s",
                               n++ ? ", " : "", i, r->id, fault_kind_name[r->kind], r->part, fault_on(r, now) ? "true" : "false",
                               fault_armed(r) ? "true" : "false");
        if (!fault_armed(r)) {
            g_string_append_printf(o, ", \"from_ms\": %.3f", r->from / 1e6);
        }
        if (r->until) {
            g_string_append_printf(o, ", \"until_ms\": %.3f", r->until / 1e6);
        }
        if (r->fired_at) {
            g_string_append_printf(o, ", \"fired_ms\": %.3f", r->fired_at / 1e6);
        }
        if ((r->kind == FK_MOTOR_SKIP || r->kind == FK_MOTOR_SLIP) && r->part < NAXIS && s->axis[r->part].steps_per_mm > 0) {
            g_string_append_printf(o, ", \"lost_mm\": %.3f", r->lost / s->axis[r->part].steps_per_mm);
        }
        if (r->kind == FK_FILAMENT_RUNOUT && s->axis[AXIS_E].steps_per_mm > 0) {
            g_string_append_printf(o, ", \"pushed_nothing_mm\": %.3f", r->lost / s->axis[AXIS_E].steps_per_mm);
        }
        if (r->kind == FK_THERM_OFF_BLOCK && r->held > -999) {
            g_string_append_printf(o, ", \"sensor_c\": %.1f", r->held);
        }
        if (r->kind == FK_THERM_STUCK && r->held >= 0) {
            g_string_append_printf(o, ", \"reading\": %.0f", r->held);
        }
        if (fault_is_heater(r->kind) || fault_is_thermistor(r->kind)) {
            Heater *h = faults_heater(s, r->part);

            if (h) {
                /* the part's own temperature, as its emulator last worked it out (the World's) */
                int g = r->part - 2 - NHOTEND_MORE;
                double t = r->part < 2 ? s->w->temp[r->part] : g < 0 ? s->w->temp_more[r->part - 2] : g < NGENERIC ? s->w->gen_temp[g] : h->temp;

                g_string_append_printf(o, ", \"part_c\": %.1f", t);
            }
        }
        g_string_append(o, "}");
    }
    g_string_append(o, "]}");
}
