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
 */
#define FS_NDIST        16
enum { FS_POS = 1, FS_FORCE };                  /* a term: the motor's position error (um), or a force (mm/s^2) */
enum { FS_PER_ELEC = 1, FS_PER_REV, FS_PER_MM, FS_PER_FAN };
#define FS_MSCNT        1024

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
} FsDist;

typedef struct FsProfile {
    int n;
    FsDist d[FS_NDIST];
    bool force, fan;                /* has forces; ... a fan's among them (sub-steps) */
    double odr_ppm, delay_ns, jitter_ns;    /* the sensor's timing */
} FsProfile;

/* the motors as the terms need them: steps a mm, kinematics, and how MSCNT goes with the count */
typedef struct FsMotors {
    double steps_per_mm[4];
    bool corexy;
    int32_t off[4], inc[4];         /* MSCNT = off + inc * count (mod 1024); inc 0: not known (taken as 16 microsteps, down) */
} FsMotors;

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

/* MSCNT after one step pulse: 2^MRES (one microstep of 256 is 1), down while DIR is high, unless GCONF.shaft */
static int fs_mscnt_step(int mscnt, int mres, bool dir_high, bool shaft)
{
    int m = 1 << MAX(0, MIN(8, mres));

    return (mscnt + ((dir_high != shaft) ? -m : m)) & (FS_MSCNT - 1);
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
            fs_motor_axes(m, d->motor, d->amp * 1e-3 * sin(fs_angle(d, m, cnt, t_s)), du);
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
                double v = d->amp * sin(fs_angle(d, m, cnt, t_s));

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
            e += p->d[i].amp * sin(fs_angle(&p->d[i], m, cnt, 0));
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
} FsFollow;
