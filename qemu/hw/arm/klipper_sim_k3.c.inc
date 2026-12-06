/*
 * The Creality K3's mainboard chip (a GD32H737 with Creality's Klipper firmware and GigaDevice's
 * motor library, "mclib"): what its firmware does beyond Klipper's own commands.  Included by
 * klipper_sim.c.inc; no QEMU in it.  The chip is told by its dictionary: an H737 with
 * arm_imu_home_motion and config_mclib's long form (bandwidth, pwm_freq_hz).
 *
 * Written from what the firmware's code does (read, not run: ~/scribbler-work/src/k3-controller.md
 * 2.3-2.5) in our own words.
 *
 * The motors.  The chip drives X, Y and Z itself (four half-bridges a motor, two coil currents
 * measured); Klipper steps them on "pins" of port J that the firmware catches: PJ(4m) step,
 * PJ(4m+1) dir, PJ(4m+2) enable (low: on), PJ(4m+3) the motor's stall flag, read as an end
 * switch - X and Y home against the frame by it.  As on the Creator 5, the simulated chip is a
 * perfect commutator: each step moves the rotor one microstep, and the board moves the axis by
 * the step pin's pulse - with the belt's give and the frame as for the emulated chip
 * (printer_boards.c axis_step_give()).
 *   config_mclib (this long form)        stepper 0-2 (motor m: PJ(4m)..PJ(4m+3)); kept
 *   mclib_config_microstep, _set_current, _config_stalldetect, _set_resonance_damp   the Creator
 *                                        5's handlers (klipper_sim_c5.c.inc): kept, the current
 *                                        told to the board (KsHw.motor_amps: the belt's give)
 *   mclib_config_stallthrs_add 0         kept; another value: stops with "no model" (the firmware
 *                                        would shut down on its second threshold while slow)
 *   mclib_identify_motor                 nothing (the firmware's handler only looks the oid up)
 *   mclib_set_pid_params                 kept; nothing changes for a perfect current loop
 *
 * The stall flag, as the firmware makes it.  Its measure is the current vector crossed with the
 * back-EMF it estimates, low-passed (0.005 a control step, at pwm_freq_hz: some 10 ms); the flag
 * is the measure below stallthrs (/1000), bit 1 below stallthrs_add.  Published only while the
 * motor runs (a step within 0x7f2815 << (8 - mstep) ticks of 100 MHz, 0.67 s for 32 microsteps),
 * steps no slower than 600000 >> mstep ticks of 100 MHz (33 mm/s on X and Y), and more than 16
 * full-step boundaries have been crossed since a slower step or the start - else 0; 0 when the
 * motor is off.  OURS: the measure's input is the true one, run current x Km x the shaft's speed
 * (from the step interval; 200 full steps a turn), and 0 while the board says the axis is held
 * by the frame (KsHw.motor_blocked) or the steps have stopped - where the firmware has its
 * sliding-mode observer's estimate, with its noise and lag.  The 10 ms filter is kept: it is
 * the delay between the knock and the flag that Creality's IMU homing measures.
 *
 * IMU homing (arm_imu_home_motion oid axis gate_steps capture_steps oid_xstp oid_ystp
 * swap_out_pin): the wire swap_out_pin (PB4) to the tool head's PA15 starts and ends the tool
 * head's accelerometer capture.  The oid is not looked up.  Arming: a session more, the chosen
 * stepper's (axis 0: oid_xstp, else oid_ystp) position kept, the wire an output, high;
 * ack_imu_home_motion state 1.  When that stepper is gate_steps from there: the wire low,
 * state 2, report_imu_home_motion event 1.  When an end switch of this chip then stops its
 * steppers: the wire high, state 0, event 2, and the wire an input with the chip's pull-up.
 * disarm_imu_home_motion: armed under another oid - "Invalid disarm_imu_home_motion oid"; state
 * 2 ends first as above; the wire written high; ack state 0.  The reports carry mcu_clock 0 and
 * step_pos 0, as the firmware's do; capture_steps is kept and not used, as there.
 *
 * get_stepper_step_num oid stepper_x_oid stepper_y_oid   stepper_step_num: the steps each has
 *   made (either way) since clean_stepper_step_num (which zeroes every stepper's count)
 * query_gpio_input_status oid gpio_pin   gpio_input_status: the pin's level (port J: as written);
 *   pins past PJ15 0; the oid is not looked up
 * config_eddy_xy oid pin   the eddy sensor's capture input: PA0-3, PA5, PA15, PD11-15, else "Not a
 *   valid Capture pin".  The scans (eddy_xy_start/stop_line/scan: Creality's nozzle offset
 *   calibration, XYZ_OFFSET_CALC) have NO model: they stop the chip by name.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_ACK_IMU_HOME, "ack_imu_home_motion oid=%c session_id=%u state=%c");
KS_RESPONSE(KR_REPORT_IMU_HOME, "report_imu_home_motion oid=%c session_id=%u event_type=%c mcu_clock=%u step_pos=%i");
KS_RESPONSE(KR_STEPPER_STEP_NUM, "stepper_step_num oid=%c step_x=%u step_y=%u");
KS_RESPONSE(KR_GPIO_INPUT_STATUS, "gpio_input_status oid=%c status=%c");

KS_KIND(KO_K3_EDDY, NULL, NULL, sizeof(int));

#define K3_MOTORS       3
#define K3_FULL_STEPS   200             /* a turn of the shaft (the firmware: 50 pole pairs) */
#define K3_FILTER       0.005           /* the stall measure's low pass, a control step */

typedef struct KsK3Motor {
    KsObj *mc;                          /* its config_mclib oid (KO_MCLIB); NULL: not configured */
    uint32_t pwm_hz;                    /* control steps a second */
    double x;                           /* the stall measure, low-passed, as at x_at */
    uint64_t x_at;
    double y;                           /* what it goes towards from x_at on, while the rotor turns (until turn_end) */
    uint64_t turn_end;
    uint64_t last_step;                 /* the clock of its last step */
    uint32_t interval;                  /* chip ticks between its last two steps */
    uint16_t angle;                     /* the commanded electrical angle (65536 a turn of four full steps) */
    uint8_t steady;                     /* full-step boundaries since a slow step */
    bool run, on;                       /* stepped lately; switched on (as last seen) */
} KsK3Motor;

typedef struct KsK3Chip {
    bool k3;
    int pj0;                            /* PJ0's number */
    KsK3Motor m[K3_MOTORS];
    struct {
        uint8_t oid, session, state;    /* state 0 idle, 1 armed, 2 past the gate */
        uint32_t gate, capture;
        int stepper, pin;
        int64_t start;
    } imu;
    uint32_t *made;                     /* steps each stepper oid has made since clean_stepper_step_num */
    int nmade;
} KsK3Chip;

static KsFamily ks_family_k3;
#define ks_k3_chip(k)   ((KsK3Chip *)KS_STATE(k, k3))

static void ks_k3_init(KSim *k)
{
    KsK3Chip *c = ks_k3_chip(k);
    bool arm = false, mclib = false;
    int i;

    for (i = 0; i < KS_IDS; i++) {
        if (k->cmd[i].known) {
            arm |= !strcmp(k->cmd[i].name, "arm_imu_home_motion");
            mclib |= !strcmp(k->cmd[i].name, "config_mclib") && k->cmd[i].nargs == 9;
        }
    }
    c->k3 = arm && mclib && !strncmp(k->mcu, "gd32h737", 8);
    c->pj0 = ks_pin_number(k, "PJ0", 3);
    if (c->pj0 < 0) {
        c->k3 = false;
    }
}

static void ks_k3_start(KSim *k)
{
    KsK3Chip *c = ks_k3_chip(k);

    memset(c->m, 0, sizeof(c->m));
    memset(&c->imu, 0, sizeof(c->imu));
    free(c->made);
    c->made = NULL;
    c->nmade = 0;
}

static void ks_k3_free(KSim *k)
{
    free(ks_k3_chip(k)->made);
}

/* the motor whose pins these are (step: pin 0 of its four, stall flag: pin 3); -1: none */
static int ks_k3_motor(KSim *k, int pin, int which)
{
    KsK3Chip *c = ks_k3_chip(k);
    int n = pin - c->pj0;

    if (!c->k3 || n < 0 || n >= 4 * K3_MOTORS || n % 4 != which) {
        return -1;
    }
    return n / 4;
}

static double ks_k3_secs(KSim *k, uint64_t ticks)
{
    return ticks / k->freq;
}

/* the chip's ticks in the firmware's timer's (100 MHz) */
static uint64_t ks_k3_t100(KSim *k, uint64_t ticks)
{
    return (uint64_t)(ticks * (1e8 / k->freq));
}

/* the measure brought on to `now`: towards y while the rotor turns, then towards 0 */
static void ks_k3_filter(KSim *k, KsK3Motor *m, uint64_t now)
{
    double per_s = -log(1 - K3_FILTER) * (m->pwm_hz ? m->pwm_hz : 20000);
    uint64_t mid = MIN(now, MAX(m->x_at, m->turn_end));

    if (now <= m->x_at) {
        return;
    }
    if (mid > m->x_at) {
        m->x = m->y + (m->x - m->y) * exp(-per_s * ks_k3_secs(k, mid - m->x_at));
    }
    if (now > mid) {
        m->x *= exp(-per_s * ks_k3_secs(k, now - mid));
    }
    m->x_at = now;
}

/* whether the motor is switched on: its enable pin low, as Klipper last drove it */
static bool ks_k3_on(KSim *k, int motor)
{
    return k->pin_level[(ks_k3_chip(k)->pj0 + 4 * motor + 2) & 0xff] == 0;
}

/* what the motor's state comes to by `now` without a step: off, or held (no step for long) */
static void ks_k3_idle(KSim *k, int motor, uint64_t now)
{
    KsK3Motor *m = &ks_k3_chip(k)->m[motor];
    uint32_t mstep = ks_mclib(m->mc)->mstep;

    if (!ks_k3_on(k, motor)) {
        m->on = m->run = false;         /* (switched off: the firmware clears its observer and stall state) */
        m->steady = 0;
        m->x = m->y = 0;
        m->turn_end = 0;
        return;
    }
    if (m->run && ks_k3_t100(k, now - m->last_step) > ((uint64_t)0x7f2815 << (8 - MIN(mstep, 8)))) {
        m->run = false;                 /* held: the next step starts it again */
        m->steady = 0;
    }
}

/* the board is told the current the motor is run at (how far its belt gives against the frame) */
static void ks_k3_current(KSim *k, KsObj *o)
{
    KsK3Chip *c = ks_k3_chip(k);
    KsMclib *ml = ks_mclib(o);

    if (c->k3 && ml->k3 && k->hw.motor_amps && ml->stepper >= 0 && ml->stepper < K3_MOTORS) {
        k->hw.motor_amps(k->hw.opaque, c->pj0 + 4 * ml->stepper, ml->run_ma / 1000.0);
    }
}

/* a step of one of the motors */
static void ks_k3_motor_step(KSim *k, int motor, KsObj *st)
{
    KsK3Motor *m = &ks_k3_chip(k)->m[motor];
    KsMclib *ml;
    double w;
    bool blocked;

    if (!m->mc) {
        return;
    }
    ml = ks_mclib(m->mc);
    ks_k3_filter(k, m, k->now);
    ks_k3_idle(k, motor, k->now);
    if (!ks_k3_on(k, motor)) {
        return;                         /* (no field: the rotor does not follow) */
    }
    if (!m->on) {
        m->on = true;
        m->angle = 0x2000;              /* switched on: 45 degrees, both coils alike */
    }
    if (!m->run) {
        m->run = true;
        ks_k3_current(k, m->mc);
    }
    m->interval = st->u.st.interval;
    m->angle += (st->u.st.dir ? 1 : -1) * (1 << (14 - MIN(ml->mstep, 14)));
    if (!(m->angle & 0x3fff) && m->steady < 255) {
        m->steady++;
    }
    if (ks_k3_t100(k, m->interval) > (600000u >> MIN(ml->mstep, 16))) {
        m->steady = 0;                  /* slower than the firmware trusts its measure at */
    }
    blocked = k->hw.motor_blocked && k->hw.motor_blocked(k->hw.opaque, st->u.st.step_pin);
    w = 2 * M_PI / (K3_FULL_STEPS * (double)(1u << MIN(ml->mstep, 16))) / ks_k3_secs(k, MAX(m->interval, 1));
    m->y = blocked ? 0 : ml->run_ma / 1000.0 * ml->km * 1e-6 * w;
    m->turn_end = k->now + 2 * (uint64_t)m->interval;       /* (no next step by then: the rotor has stopped) */
    m->last_step = k->now;
}

/* the stall flag as the firmware publishes it */
static int ks_k3_flag(KSim *k, int motor)
{
    KsK3Motor *m = &ks_k3_chip(k)->m[motor];
    KsMclib *ml;
    double x;

    if (!m->mc) {
        return 0;
    }
    ml = ks_mclib(m->mc);
    ks_k3_filter(k, m, k->now);
    ks_k3_idle(k, motor, k->now);
    if (!m->run || m->steady <= 16 || ks_k3_t100(k, m->interval) > (600000u >> MIN(ml->mstep, 16))) {
        return 0;
    }
    x = fabs(m->x);
    return (ml->stallthrs / 1000.0 > x) | (ml->stallthrs_add / 1000.0 > x) << 1;
}

static int ks_k3_pin(KSim *k, int pin)
{
    int motor = ks_k3_motor(k, pin, 3);

    return motor < 0 ? -1 : ks_k3_flag(k, motor);
}

/* ---- IMU homing ---- */

static void ks_k3_imu_end(KSim *k, bool input)
{
    KsK3Chip *c = ks_k3_chip(k);

    ks_pin_out(k, c->imu.pin, 1);
    c->imu.state = 0;
    KS_SEND(k, KR_REPORT_IMU_HOME, c->imu.oid, c->imu.session, 2, 0, 0);
    if (input) {
        k->hw.pin_input(k->hw.opaque, c->imu.pin, 1);
    }
}

static void ks_k3_step(KSim *k, KsObj *o)
{
    KsK3Chip *c = ks_k3_chip(k);
    int motor;

    if (!c->k3) {
        return;
    }
    if (o->oid >= c->nmade) {
        int n = MAX(o->oid + 1, k->noid);

        c->made = realloc(c->made, n * sizeof(*c->made));
        memset(c->made + c->nmade, 0, (n - c->nmade) * sizeof(*c->made));
        c->nmade = n;
    }
    c->made[o->oid]++;
    motor = ks_k3_motor(k, o->u.st.step_pin, 0);
    if (motor >= 0) {
        ks_k3_motor_step(k, motor, o);
    }
    if (c->imu.state == 1 && o->oid == c->imu.stepper) {
        int64_t d = o->u.st.pos - c->imu.start;

        if ((uint64_t)(d < 0 ? -d : d) >= c->imu.gate) {
            ks_pin_out(k, c->imu.pin, 0);
            c->imu.state = 2;
            KS_SEND(k, KR_REPORT_IMU_HOME, c->imu.oid, c->imu.session, 1, 0, 0);
        }
    }
}

static void ks_k3_triggered(KSim *k, KsObj *es)
{
    KsK3Chip *c = ks_k3_chip(k);

    if (c->k3 && c->imu.state == 2) {
        ks_k3_imu_end(k, true);
    }
}

static void ks_arm_imu_home(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Chip *c = ks_k3_chip(k);
    int stepper = a[1] ? a[5] : a[4];
    KsObj *st = ks_obj(k, stepper, KO_STEPPER);

    if (!st) {
        return;
    }
    c->imu.oid = a[0];
    c->imu.gate = a[2];
    c->imu.capture = a[3];
    c->imu.stepper = stepper;
    c->imu.session++;
    c->imu.start = st->u.st.pos;
    c->imu.state = 1;
    c->imu.pin = a[6];
    ks_pin_out(k, c->imu.pin, 1);
    KS_SEND(k, KR_ACK_IMU_HOME, c->imu.oid, c->imu.session, c->imu.state);
}

static void ks_disarm_imu_home(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Chip *c = ks_k3_chip(k);
    bool ended = false;

    if (!c->imu.state) {
        KS_SEND(k, KR_ACK_IMU_HOME, a[0], c->imu.session, 0);
        return;
    }
    if (a[0] != c->imu.oid) {
        ks_shutdown(k, "Invalid disarm_imu_home_motion oid");
        return;
    }
    if (c->imu.state == 2) {
        ks_k3_imu_end(k, false);
        ended = true;
    }
    c->imu.state = 0;
    ks_pin_out(k, c->imu.pin, 1);
    if (ended) {
        k->hw.pin_input(k->hw.opaque, c->imu.pin, 1);      /* (the firmware's main loop, after the handler) */
    }
    KS_SEND(k, KR_ACK_IMU_HOME, c->imu.oid, c->imu.session, 0);
}

/* ---- the motors' configuration ---- */

static void ks_k3_config_mclib(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Chip *c = ks_k3_chip(k);
    KsObj *o;

    if (!c->k3 || a[1] >= K3_MOTORS) {
        ks_no_model(k, "config_mclib");     /* (a fourth motor: the firmware has its record but no timer for it) */
        return;
    }
    o = ks_obj_new(k, a[0], KO_MCLIB);
    if (o) {
        ks_mclib(o)->stepper = a[1];
        ks_mclib(o)->km = a[4];
        ks_mclib(o)->k3 = true;
        c->m[a[1]].mc = o;
        c->m[a[1]].pwm_hz = a[8];
    }
}

static void ks_k3_stallthrs_add(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_MCLIB);

    if (o && a[1]) {
        ks_no_model(k, "mclib_config_stallthrs_add");
        return;
    }
    if (o) {
        ks_mclib(o)->stallthrs_add = a[1];
    }
}

/* ---- small ones ---- */

static void ks_k3_step_num(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Chip *c = ks_k3_chip(k);
    KsObj *x = ks_obj(k, a[1], KO_STEPPER), *y = x ? ks_obj(k, a[2], KO_STEPPER) : NULL;

    if (y) {
        KS_SEND(k, KR_STEPPER_STEP_NUM, a[0], x->oid < c->nmade ? c->made[x->oid] : 0, y->oid < c->nmade ? c->made[y->oid] : 0);
    }
}

static void ks_k3_step_num_clean(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Chip *c = ks_k3_chip(k);

    if (c->made) {
        memset(c->made, 0, c->nmade * sizeof(*c->made));
    }
}

static void ks_k3_gpio_input(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsK3Chip *c = ks_k3_chip(k);
    int pin = a[1], v = 0;

    if (pin <= 0x9f) {
        v = c->pj0 >= 0 && pin >= c->pj0 ? k->pin_level[pin & 0xff] : k->hw.pin_in(k->hw.opaque, pin) > 0;
    }
    KS_SEND(k, KR_GPIO_INPUT_STATUS, a[0], !!v);
}

static void ks_k3_config_eddy(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    static const char *const capture[] = { "PA0", "PA1", "PA2", "PA3", "PA5", "PA15", "PD11", "PD12", "PD13", "PD14", "PD15" };
    KsObj *o;
    size_t i;

    for (i = 0; i < sizeof(capture) / sizeof(capture[0]); i++) {
        if (ks_pin_number(k, capture[i], strlen(capture[i])) == a[1]) {
            break;
        }
    }
    if (i == sizeof(capture) / sizeof(capture[0])) {
        ks_shutdown(k, "Not a valid Capture pin");
        return;
    }
    o = ks_obj_new(k, a[0], KO_K3_EDDY);
    if (o) {
        *(int *)o->x = a[1];
    }
}

static void ks_k3_take(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_obj(k, a[0], KO_MCLIB);
}

/* ---- what this family registers ---- */

static KsRsp *const ks_k3_rsps[] = { KR_ACK_IMU_HOME, KR_REPORT_IMU_HOME, KR_STEPPER_STEP_NUM, KR_GPIO_INPUT_STATUS, NULL };

static const KsCmd ks_k3_cmds[] = {
    { "config_mclib oid=%c stepper=%u rs=%u ls=%u km=%u bandwidth=%u sample_resitor=%u operational_amplifier_gain=%u pwm_freq_hz=%u",
      ks_k3_config_mclib },
    { "mclib_config_stallthrs_add oid=%c stallthrs_add=%u", ks_k3_stallthrs_add },
    { "mclib_identify_motor oid=%c umax=%u umin=%u", ks_k3_take },
    { "mclib_set_pid_params oid=%c kp=%u ki=%u", ks_k3_take },
    { "arm_imu_home_motion oid=%c axis=%c gate_steps=%u capture_steps=%u oid_xstp=%u oid_ystp=%u swap_out_pin=%u", ks_arm_imu_home },
    { "disarm_imu_home_motion oid=%c", ks_disarm_imu_home },
    { "get_stepper_step_num oid=%c stepper_x_oid=%c stepper_y_oid=%c", ks_k3_step_num },
    { "clean_stepper_step_num oid=%c", ks_k3_step_num_clean },
    { "query_gpio_input_status oid=%c gpio_pin=%c", ks_k3_gpio_input },
    { "config_eddy_xy oid=%c pin=%u", ks_k3_config_eddy },
    { NULL }
};

KSIM_REGISTER(k3, ks_k3_cmds, ks_k3_rsps, ks_k3_init, .state_size = sizeof(KsK3Chip), .start = ks_k3_start, .pin = ks_k3_pin,
              .step = ks_k3_step, .triggered = ks_k3_triggered, .free = ks_k3_free);
