/*
 * ---- FieldShaper's terms (printer_boards.c includes this in its pure part: no QEMU here) ----
 *
 * For work on motor-phase correction and input shaping that looks at phase (a FieldShaper-like tool), three things
 * on top of the resonance model (ResProfile), all off unless a profile asks for them:
 *
 *  1. A stepper driver's electrical phase.  A Trinamic driver keeps a microstep counter, MSCNT (0..1023, one turn of
 *     the current vector: four full steps), and the coil currents it sets from its sine table, MSCURACT.  Each step
 *     pulse moves MSCNT by 2^MRES (256 microsteps a full step: 1; 16: 16), down while DIR is high and up while it is
 *     low (GCONF.shaft turns that round).  That is the sense Klipper's tmc.py takes when it reads MSCNT for a
 *     stepper's phase ("1023 - mscnt" unless the direction pin is inverted).  MSCNT is 0 at power-on.  The table:
 *     CUR_A = 248 sin(2 pi (MSCNT + 0.5) / 1024), CUR_B = 248 cos(...), each held to -247..247 - the shape of the
 *     driver's default table (MSLUT, START_SIN 0, START_SIN90 247), not its exact entries.  These are ON: the
 *     firmware can read them, and counting costs a few instructions a step.
 *
 *  2. Disturbances ("disturbances" in a resonance profile, at most FS_NDIST):
 *     - a motor's position error, periodic in its electrical phase (MSCNT, "per": "electrical", the default), in its
 *       turn ("rev": "period_mm" the travel of a turn, default 40 mm) or in its travel ("mm": "period_mm"; a GT2
 *       belt's teeth: 2 mm, kind "belt").  um of the motor's own travel, put through the kinematics (CoreXY: half of
 *       it in X and in Y).  Added to the stepped position in the POSITION domain, at every microstep: nothing is
 *       sampled, so a 375 Hz electrical frequency (300 mm/s, 0.8 mm) is exact, not aliased by a 1 ms grid.
 *     - a force with the same phase ("ripple": a motor's torque ripple; "extruder": the extruder motor's, felt by
 *       the head along "dir"), in mm/s^2 (what it gives a free head), and a fan's imbalance ("fan": a force turning
 *       in "plane" at the fan's speed while it runs).  A force enters each mode as f / w^2 on its input (a mass on a
 *       spring pushed by f sits f / k further): fs_res_segment(), res_segment() with a force.
 *  3. The sensor's timing ("sensor": {"odr_error_ppm", "delay_us", "jitter_us"}): its rate off by so much (each
 *     chip's clock is its own), a delay of its filter beyond the model's (the mean over the sample's interval),
 *     a random error of each sample's instant.  Default 0: the model's chip.
 *  4. How a motor term goes with the motor's speed and direction (fs_term_size(); docs/accelerometers.md, "Errors
 *     that change with speed").  What a step-timing correction must cancel is the error as the step commands see
 *     it, so what matters is how each source enters compared with the steps:
 *     - "source": "drive" (the default): the driver's own waveform - its sine table, the two coils' mismatch, a
 *       current offset.  It is made from the commanded angle, so it goes through the current loop and the rotor
 *       exactly as the steps (and a correction made of step times) do: a lag or a fall of the current with speed
 *       shifts both alike.  Against the commanded angle it is the same at every speed and in both directions: a
 *       constant term, as before.
 *     - "rotor": a torque on the rotor tied to its own angle (detent torque, the magnetic circuit's non-linearity).
 *       The rotor trails the current vector by the load angle delta, which friction ("friction_deg") and the
 *       speed-proportional drag of eddy currents and back-EMF damping ("drag_deg", at 100 mm/s) open up:
 *       sin(delta) = sin(friction + drag v/100) / I(v), held below 0.9.  The term sits at the rotor's angle, theta -
 *       delta, so its phase moves by -h delta - one way going up, the other going down; and the magnetic spring
 *       that holds the rotor against it is I(v) cos(delta) of its standstill stiffness, so its size is
 *       um / (I(v) cos(delta)).  I(v) = 1 / sqrt(1 + (v / "corner_mms")^2): the current the driver keeps once the
 *       back-EMF eats its supply voltage (no "corner_mms": no fall).
 *     - "emf": the back-EMF's own harmonics, which the current loop does not take out entirely.  The EMF is
 *       proportional to speed and changes sign with direction: size um x |v| / 100 ("um" is its size at
 *       100 mm/s), half a turn more going down, and late by the current loop's delay ("lag_us"): a phase of
 *       -h w tau, w the term's angular rate (signed).
 *     "friction_deg", "drag_deg", "corner_mms", "lag_us" are the motor's ("motors": {"a": {...}}); "moving": "+" or
 *     "-" makes a term act only while its motor turns that way (the count up or down); "speeds": [[mm/s, um,
 *     phase_deg], ...] plants a measured table instead, by |v|, linear in between and held beyond its ends.  The
 *     speed is each motor's step rate smoothed over FS_SPEED_NS, about what the rotor's own inertia does.
 */
#define FS_NDIST        16
enum { FS_POS = 1, FS_FORCE };                  /* a term: the motor's position error (um), or a force (mm/s^2) */
enum { FS_PER_ELEC = 1, FS_PER_REV, FS_PER_MM, FS_PER_FAN };
enum { FS_SRC_DRIVE, FS_SRC_ROTOR, FS_SRC_EMF };   /* what makes a motor term: how it goes with speed (4. above) */
#define FS_MSCNT        1024
#define FS_NSPEED       32              /* a planted speed table's points at most */
#define FS_SPEED_NS     3000000         /* a motor's speed for its terms: the step rate smoothed over 3 ms */

typedef struct FsDist {
    int kind;                       /* FS_POS, FS_FORCE */
    int per;                        /* what its phase goes with: FS_PER_ELEC (MSCNT), FS_PER_REV, FS_PER_MM, FS_PER_FAN (time) */
    int motor;                      /* 0 X (CoreXY: A), 1 Y (B), 2 Z, 3 E; -1: a fan's */
    int fan;                        /* ... which fan (the description's order) */
    double period_mm;               /* FS_PER_REV, FS_PER_MM: the motor's travel in one period, mm */
    double harmonic;                /* k: k periods of the sine in one of the above */
    double amp;                     /* um (FS_POS), mm/s^2 (FS_FORCE) */
    double phase;                   /* rad */
    double hz;                      /* a fan's turns a second */
    double dir[3];                  /* a force's direction on the printer's axes; all 0: along the motor's travel */
    double plane[2][3];             /* a fan's: the force is plane[0] at phase 0, plane[1] a quarter turn later */
    int source;                     /* a motor's: FS_SRC_DRIVE, FS_SRC_ROTOR, FS_SRC_EMF */
    int moving;                     /* 0: either way; 1, -1: only while the motor's count goes up (down) */
    int nspeed;                     /* a planted table instead of the above: [|v| mm/s, amp, phase rad], |v| rising */
    double speed[FS_NSPEED][3];
} FsDist;

/* a motor's, for its "rotor" and "emf" terms */
typedef struct FsMotorModel {
    double friction_deg, drag_deg;  /* the load angle from friction, and the drag's at 100 mm/s (electrical degrees) */
    double corner_mms;              /* the speed where the back-EMF has the current down to 1/sqrt(2); 0: it never falls */
    double lag_us;                  /* the current loop's delay */
} FsMotorModel;

typedef struct FsProfile {
    int n;
    FsDist d[FS_NDIST];
    bool force, fan;                /* has forces; ... a fan's among them (sub-steps) */
    bool speed;                     /* a term goes with its motor's speed or direction */
    FsMotorModel mot[4];
    double odr_ppm, delay_ns, jitter_ns;    /* the sensor's timing */
} FsProfile;

/* the motors as the terms need them: steps a mm, kinematics, how MSCNT goes with the count, and how they move */
typedef struct FsMotors {
    double steps_per_mm[4];
    bool corexy;
    int32_t off[4], inc[4];         /* MSCNT = off + inc * count (mod 1024); inc 0: not known (taken as 16 microsteps, down) */
    double v[4];                    /* each motor's speed, mm/s, + with its count going up (fs_speed_step()) */
    int dir[4];                     /* ... the way it went last: 1, -1 (0: not known, taken as 1) */
} FsMotors;

/* a motor's speed at its step at t (ns) that moved its count by delta: the step rate smoothed over FS_SPEED_NS */
static void fs_speed_step(int64_t *last, double *v, int *dir, int64_t t, int64_t delta, double steps_per_mm)
{
    if (!delta || steps_per_mm <= 0) {
        return;
    }
    if (*last && t > *last) {
        double dt = (t - *last) / 1e9, inst = (double)delta / steps_per_mm / dt;

        *v += (inst - *v) * (1 - exp(-(t - *last) / (double)FS_SPEED_NS));
    }
    *last = t;
    *dir = delta > 0 ? 1 : -1;
}

/* the electrical phase of a motor at a count, 0..1023 */
static int fs_mscnt_at(const FsMotors *m, int motor, int64_t count)
{
    int32_t inc = m->inc[motor] ? m->inc[motor] : -16;

    return (int)(((int64_t)m->off[motor] + (int64_t)inc * count) & (FS_MSCNT - 1));
}

/* MSCURACT for an MSCNT: CUR_A in bits 8..0, CUR_B in 24..16, each 9-bit two's complement */
static uint32_t fs_mscuract(int mscnt, int *cur_a, int *cur_b)
{
    double ph = 2 * M_PI * (mscnt + 0.5) / FS_MSCNT;
    int a = (int)lrint(248 * sin(ph)), b = (int)lrint(248 * cos(ph));

    a = MAX(-247, MIN(247, a));
    b = MAX(-247, MIN(247, b));
    if (cur_a) {
        *cur_a = a;
    }
    if (cur_b) {
        *cur_b = b;
    }
    return (uint32_t)(a & 0x1ff) | (uint32_t)(b & 0x1ff) << 16;
}

/*
 * A Trinamic driver's view of its motor's motion (TMC2209 datasheet 5.2 TSTEP, 5.5 DRV_STATUS; TMC2240's alike):
 *   - TSTEP: the time between two 1/256 microsteps in the driver's clocks, from its step input: the gap between its
 *     last two pulses (or the time since the last, once that is longer: the motor slowing to a stop) over 2^MRES;
 *     2^20 - 1 when it overflows or the motor stands.
 *   - stst: 2^20 clocks after the last step pulse (about 87 ms).
 *   - stealth: stealthChop is on (a TMC2209's GCONF.en_spreadcycle clear, a TMC2240's GCONF.en_pwm_mode set) and
 *     the motor no faster than TPWMTHRS (TSTEP >= TPWMTHRS; 0 means no limit).
 *   - CS_ACTUAL: the run current IRUN while it moves and for TPOWERDOWN x 2^18 clocks after stst, then down one step
 *     every IHOLDDELAY x 2^18 clocks (0: at once) to the hold current IHOLD.  Before any step: IHOLD.  CoolStep
 *     is not modelled: with it on, a real driver would lower the current while the load is light.
 * The rest (temperature, short and open-load flags, a TMC2240's SG_RESULT) stays 0.
 */
typedef struct FsDrvRegs {
    uint32_t gconf, ihold_irun, tpowerdown, tpwmthrs;
    int mres;                       /* 2^mres 1/256 microsteps a pulse */
    double fclk;                    /* the driver's clock, Hz */
    bool tmc2240;                   /* its DRV_STATUS layout and GCONF's stealthChop bit */
    bool stepped;                   /* it has had a step pulse; then: */
    int64_t since_ns, gap_ns;       /* ... the time since the last, and between the last two (0: just the one) */
} FsDrvRegs;

/* DRV_STATUS, and TSTEP in *tstep */
static uint32_t fs_drv_motion(const FsDrvRegs *r, uint32_t *tstep)
{
    double clk = r->fclk / 1e9, since = r->since_ns * clk, gap = r->gap_ns ? r->gap_ns * clk : since;
    double t = MAX(gap, since) / (1 << MAX(0, MIN(8, r->mres)));
    bool stst = !r->stepped || since >= (1 << 20), stealth;
    int ihold = r->ihold_irun & 0x1f, irun = r->ihold_irun >> 8 & 0x1f, delay = r->ihold_irun >> 16 & 15;
    int cs = r->stepped ? irun : ihold;
    uint32_t ts = stst || t >= 0xfffff ? 0xfffff : (uint32_t)t;

    if (r->stepped && stst) {
        double down = since - (1 << 20) - (double)(r->tpowerdown & 0xff) * (1 << 18);

        if (down >= 0) {
            int n = delay ? 1 + (int)(down / (delay * (double)(1 << 18))) : 32;

            cs = irun > ihold ? MAX(ihold, irun - n) : ihold;
        }
    }
    stealth = (r->tmc2240 ? (r->gconf >> 2 & 1) : !(r->gconf >> 2 & 1)) &&
              (!(r->tpwmthrs & 0xfffff) || ts >= (r->tpwmthrs & 0xfffff));
    if (tstep) {
        *tstep = ts;
    }
    return (uint32_t)stst << 31 | (uint32_t)(cs & 0x1f) << 16 | (uint32_t)stealth << (r->tmc2240 ? 14 : 30);
}

/* MSCNT after one step pulse: 2^MRES (one microstep of 256 is 1), down while DIR is high, unless GCONF.shaft */
static int fs_mscnt_step(int mscnt, int mres, bool dir_high, bool shaft)
{
    int m = 1 << MAX(0, MIN(8, mres));

    return (mscnt + ((dir_high != shaft) ? -m : m)) & (FS_MSCNT - 1);
}

/* a motor's electrical period: the travel of four full steps, mm */
static double fs_elec_mm(const FsMotors *m, int k)
{
    return m->steps_per_mm[k] > 0 ? FS_MSCNT / (abs(m->inc[k] ? m->inc[k] : 16) * m->steps_per_mm[k]) : 1;
}

/* the travel of one period of a term on its motor, mm */
static double fs_period_mm(const FsDist *d, const FsMotors *m)
{
    return d->per == FS_PER_ELEC ? fs_elec_mm(m, d->motor) : MAX(d->period_mm, 1e-6);
}

/*
 * A motor term's size (um or mm/s^2) at its motor's speed and direction, and what that adds to its phase (rad):
 * 4. at the top.  A term that does not go with speed: its own size, nothing added.
 */
static inline double fs_term_size(const FsProfile *p, const FsDist *d, const FsMotors *m, double *dphase)
{
    const FsMotorModel *mm;
    double v, I, delta, per, amp;
    int k = d->motor, way;

    *dphase = 0;
    if (!p->speed || k < 0 || k > 3 || d->per == FS_PER_FAN || (!d->moving && !d->nspeed && d->source == FS_SRC_DRIVE)) {
        return d->amp;
    }
    v = m->v[k];
    way = v > 0 ? 1 : v < 0 ? -1 : m->dir[k] ? m->dir[k] : 1;
    if (d->moving && d->moving != way) {
        return 0;
    }
    if (d->nspeed) {
        double a = fabs(v), ph;
        int i = 0;

        if (a <= d->speed[0][0] || d->nspeed == 1) {
            amp = d->speed[0][1];
            ph = d->speed[0][2];
        } else if (a >= d->speed[d->nspeed - 1][0]) {
            amp = d->speed[d->nspeed - 1][1];
            ph = d->speed[d->nspeed - 1][2];
        } else {
            double f, dp;

            while (i + 2 < d->nspeed && a > d->speed[i + 1][0]) {
                i++;
            }
            f = (a - d->speed[i][0]) / MAX(d->speed[i + 1][0] - d->speed[i][0], 1e-9);
            dp = remainder(d->speed[i + 1][2] - d->speed[i][2], 2 * M_PI);     /* (the shorter way round) */
            amp = d->speed[i][1] + f * (d->speed[i + 1][1] - d->speed[i][1]);
            ph = d->speed[i][2] + f * dp;
        }
        *dphase = ph - d->phase;
        return amp;
    }
    mm = &p->mot[k];
    per = fs_period_mm(d, m);
    I = mm->corner_mms > 0 ? 1 / sqrt(1 + (v / mm->corner_mms) * (v / mm->corner_mms)) : 1;
    switch (d->source) {
    case FS_SRC_ROTOR:
        delta = way * asin(MIN(0.9, sin((mm->friction_deg + mm->drag_deg * fabs(v) / 100) * M_PI / 180) / I));
        /* (delta is electrical: on a term of another period, the same travel) */
        *dphase = -d->harmonic * delta * fs_elec_mm(m, k) / per;
        return d->amp / (I * cos(delta));
    case FS_SRC_EMF:
        *dphase = -d->harmonic * 2 * M_PI * v / per * mm->lag_us * 1e-6 + (way < 0 ? M_PI : 0);
        return d->amp * fabs(v) / 100;
    default:
        return d->amp;
    }
}

/* a term's phase angle (rad) at a motor's count; t_s: the time (s), for a fan */
static double fs_angle(const FsDist *d, const FsMotors *m, const int64_t *cnt, double t_s)
{
    int k = d->motor;
    double mm;

    switch (d->per) {
    case FS_PER_ELEC:
        return d->harmonic * 2 * M_PI * fs_mscnt_at(m, k, cnt[k]) / FS_MSCNT + d->phase;
    case FS_PER_REV:
    case FS_PER_MM:
        mm = m->steps_per_mm[k] > 0 ? cnt[k] / m->steps_per_mm[k] : 0;
        return d->harmonic * 2 * M_PI * mm / MAX(d->period_mm, 1e-6) + d->phase;
    default:
        return d->harmonic * 2 * M_PI * d->hz * t_s + d->phase;
    }
}

/* a motor's own travel (mm) onto the printer's axes */
static void fs_motor_axes(const FsMotors *m, int motor, double v, double *out)
{
    if (motor <= 1 && m->corexy) {
        out[0] += v / 2;
        out[1] += motor ? -v / 2 : v / 2;
    } else if (motor <= 2) {
        out[motor] += v;
    }
}

/*
 * The terms at the motors' counts cnt[4] and time t_s: du, the position error on the printer's axes (mm), and f,
 * the force (mm/s^2).  fan_on: a bit for each fan that runs; which: FS_ALL, FS_NO_FANS (what goes with the counts
 * only), FS_FANS (only the fans: m and cnt may be NULL).  du or f may be NULL.  One motor's own position error
 * (um) at its count: fs_motor_error().
 */
enum { FS_ALL, FS_NO_FANS, FS_FANS };          /* fs_terms(): which */

static void fs_terms(const FsProfile *p, const FsMotors *m, const int64_t *cnt, double t_s, uint32_t fan_on, int which,
                     double *du, double *f)
{
    int i, j;

    if (du) {
        du[0] = du[1] = du[2] = 0;
    }
    if (f) {
        f[0] = f[1] = f[2] = 0;
    }
    if (!p) {
        return;
    }
    for (i = 0; i < p->n; i++) {
        const FsDist *d = &p->d[i];

        if ((which == FS_FANS && d->per != FS_PER_FAN) || (which == FS_NO_FANS && d->per == FS_PER_FAN)) {
            continue;
        }
        if (d->kind == FS_POS && du && d->motor >= 0 && d->motor <= 2) {
            double dp, a = fs_term_size(p, d, m, &dp);

            fs_motor_axes(m, d->motor, a * 1e-3 * sin(fs_angle(d, m, cnt, t_s) + dp), du);
        } else if (d->kind == FS_FORCE && f) {
            if (d->per == FS_PER_FAN) {
                double a = fs_angle(d, m, cnt, t_s);

                if (fan_on >> d->fan & 1) {
                    for (j = 0; j < 3; j++) {
                        f[j] += d->amp * (cos(a) * d->plane[0][j] + sin(a) * d->plane[1][j]);
                    }
                }
                continue;
            }
            {
                double dp, a = fs_term_size(p, d, m, &dp), v = a * sin(fs_angle(d, m, cnt, t_s) + dp);

                if (d->dir[0] || d->dir[1] || d->dir[2]) {
                    for (j = 0; j < 3; j++) {
                        f[j] += v * d->dir[j];
                    }
                } else {
                    fs_motor_axes(m, d->motor, v, f);
                }
            }
        }
    }
}

/* one motor's own position error at its count, um (the export's STEP records) */
static double fs_motor_error(const FsProfile *p, const FsMotors *m, int motor, const int64_t *cnt)
{
    double e = 0;
    int i;

    for (i = 0; p && i < p->n; i++) {
        if (p->d[i].kind == FS_POS && p->d[i].motor == motor) {
            double dp, a = fs_term_size(p, &p->d[i], m, &dp);

            e += a * sin(fs_angle(&p->d[i], m, cnt, 0) + dp);
        }
    }
    return e;
}

/* a mode's input with the force f on the head: its drive of the stepped place, and f / w^2 */
static double fs_mode_in(const ResMode *m, const ResCoef *c, const double *u, const double *f)
{
    return res_dot(m->drive, u) + (f ? res_dot(m->drive, f) / (c->w * c->w) : 0);
}

/* the "steps" modes' acceleration at the sensor (res_steps_acc()) with a force on the head */
static void fs_steps_acc(const ResProfile *p, const ResCoef *c, const ResState *s, const double *u, const double *f, double *acc)
{
    int k, j;

    acc[0] = acc[1] = acc[2] = 0;
    for (k = 0; k < p->n; k++) {
        const ResMode *m = &p->m[k];
        double a;

        if (m->head) {
            continue;
        }
        a = res_mode_acc(&c[k], fs_mode_in(m, &c[k], u, f), s->x[k], s->v[k]) * c[k].gain;
        for (j = 0; j < 3; j++) {
            acc[j] += m->sense[j] * a;
        }
    }
}

/* res_segment() with a force on the head going linearly from f0 to f1 over the h seconds (NULL: none) */
static void fs_res_segment(const ResProfile *p, const ResCoef *c, ResState *s, double h, const double *u_end,
                           const double *f0, const double *f1)
{
    double acc_end[3];
    int k;

    if (h <= 0) {
        return;
    }
    for (k = 0; k < p->n; k++) {
        const ResMode *m = &p->m[k];

        if (!m->head) {
            res_osc(c[k].w, c[k].z, h, fs_mode_in(m, &c[k], s->u, f0), fs_mode_in(m, &c[k], u_end, f1), &s->x[k], &s->v[k]);
        }
    }
    fs_steps_acc(p, c, s, u_end, f1, acc_end);
    for (k = 0; k < p->n; k++) {
        const ResMode *m = &p->m[k];
        double w2 = c[k].w * c[k].w;

        if (m->head) {
            res_osc(c[k].w, c[k].z, h, -res_dot(m->drive, s->acc) / w2, -res_dot(m->drive, acc_end) / w2, &s->x[k], &s->v[k]);
        }
    }
    memcpy(s->u, u_end, sizeof(s->u));
    memcpy(s->acc, acc_end, sizeof(s->acc));
}

/* res_jump() with the force on the head now f */
static void fs_res_jump(const ResProfile *p, const ResCoef *c, ResState *s, const double *u_new, const double *f)
{
    memcpy(s->u, u_new, sizeof(s->u));
    fs_steps_acc(p, c, s, s->u, f, s->acc);
}

/* the acceleration at the sensor at this instant (res_mean() over no time) with the force f */
static void fs_res_now(const ResProfile *p, const ResCoef *c, const ResState *s, const double *f, double *out)
{
    int k, j;

    out[0] = out[1] = out[2] = 0;
    for (k = 0; k < p->n; k++) {
        const ResMode *m = &p->m[k];
        double a = m->head ? res_mode_acc(&c[k], -res_dot(m->drive, s->acc) / (c[k].w * c[k].w), s->x[k], s->v[k])
                           : res_mode_acc(&c[k], fs_mode_in(m, &c[k], s->u, f), s->x[k], s->v[k]);

        for (j = 0; j < 3; j++) {
            out[j] += m->sense[j] * a * c[k].gain;
        }
    }
}

/* what a follower of the model keeps for these terms (ResFollow.fs) */
typedef struct FsFollow {
    double du[3];                   /* the position error added to the stepped place just now, mm */
    double f[3];                    /* the force on the head just now, mm/s^2 */
    int64_t shift_ns;               /* the sensor's: the motion taken so much earlier than its time (filter delay, jitter) */
    bool point;                     /* ... and read at an instant, not as the mean over its interval (accel_exact) */
    int64_t step_t[2];              /* X's and Y's motors (CoreXY: A, B): the time of the last step taken (ns) */
    double v[2];                    /* ... their speed then (fs_speed_step()) */
    int dir[2];
} FsFollow;
