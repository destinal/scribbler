/*
 * ---- FieldShaper's terms: checks of the stand-alone test (printer_boards.c's main() calls test_fieldshaper()) ----
 * Known answers: a disturbance planted at a known amplitude and phase comes out of the model as a mass on a
 * spring says it must (H = w^2 / (w^2 - W^2 + 2 i z w W)), found again by a lock-in against the motor's own phase.
 */

/* a motor stepping at constant speed v (mm/s) along X, the head on one "steps" mode; the deviation of the head from
   where the steps put it, taken every dt, projected on cos and sin of the term's own angle at the continuous count */
typedef struct FsRun {
    double v, hz, damping, settle_s, span_s;
    FsProfile p;
    double amp, phase_deg;          /* found: amplitude (um) and phase (deg) against the reference */
} FsRun;

static double fs_wrap_deg(double d)
{
    while (d > 180) {
        d -= 360;
    }
    while (d <= -180) {
        d += 360;
    }
    return d;
}

static void fs_run(FsRun *r, double (*ref)(const FsRun *r, double t))
{
    static const double X[3] = { 1, 0, 0 };
    const double spm = 80;
    ResProfile p;
    ResCoef c[1];
    ResState s;
    FsMotors m;
    double u[3] = { 0, 0, 0 }, du[3], f[3], fz[3] = { 0, 0, 0 }, sc = 0, ss = 0, n = 0;
    int64_t cnt[4] = { 0, 0, 0, 0 };
    double t = 0, end = r->settle_s + r->span_s, step = 1 / (r->v * spm), dt = 25e-6, next = step;

    memset(&p, 0, sizeof(p));
    p.n = 1;
    p.m[0] = res_mode(r->hz, r->damping, X, X, false);
    p.fs = &r->p;
    memset(&m, 0, sizeof(m));
    m.steps_per_mm[0] = m.steps_per_mm[1] = m.steps_per_mm[2] = m.steps_per_mm[3] = spm;
    m.inc[0] = m.inc[3] = -16;                  /* 16 microsteps, DIR high going up: MSCNT down */
    m.v[0] = r->v;                              /* (going up all the time: its speed for the terms) */
    m.dir[0] = 1;
    res_coef(&p.m[0], 0, 0, &c[0]);
    fs_terms(&r->p, &m, cnt, 0, 0, FS_NO_FANS, du, f);
    u[0] = du[0];
    res_start(&p, &s, u);
    s.x[0] += f[0] / (c[0].w * c[0].w);
    while (t < end) {
        double e = MIN(next, t + dt), f0[3], f1[3];
        int j;

        /* (a fan's force goes on with the time: linear over each piece, as fs_segment()'s sub-steps) */
        fs_terms(&r->p, NULL, NULL, t, 1, FS_FANS, NULL, f0);
        fs_terms(&r->p, NULL, NULL, e, 1, FS_FANS, NULL, f1);
        for (j = 0; j < 3; j++) {
            f0[j] += f[j];
            f1[j] += f[j];
        }
        fs_res_segment(&p, c, &s, e - t, u, f0, f1);
        t = e;
        if (t >= next - 1e-12) {
            cnt[0]++;
            cnt[3]++;
            fs_terms(&r->p, &m, cnt, t, 0, FS_NO_FANS, du, f);
            u[0] = cnt[0] / spm + du[0];
            fs_res_jump(&p, c, &s, u, f);
            next += step;
        } else if (t >= r->settle_s) {
            double dev = (s.x[0] - cnt[0] / spm) * 1000, a = ref(r, t);

            sc += dev * cos(a);
            ss += dev * sin(a);
            n++;
        }
    }
    (void)fz;
    /* dev = A sin(a + psi) = A cos(psi) sin(a) + A sin(psi) cos(a) */
    r->amp = 2 * hypot(sc, ss) / n;
    r->phase_deg = atan2(sc, ss) * 180 / M_PI;
}

/* the reference angle of a term at the motor's continuous count: the electrical phase (MSCNT falls 16 a microstep) */
static double fs_ref_elec(const FsRun *r, double t)
{
    return r->p.d[0].harmonic * 2 * M_PI * (-16.0 * r->v * 80 * t) / FS_MSCNT + r->p.d[0].phase;
}

static double fs_ref_mm(const FsRun *r, double t)
{
    return r->p.d[0].harmonic * 2 * M_PI * r->v * t / r->p.d[0].period_mm + r->p.d[0].phase;
}

static double fs_ref_fan(const FsRun *r, double t)
{
    return r->p.d[0].harmonic * 2 * M_PI * r->p.d[0].hz * t + r->p.d[0].phase;
}

/* what the model must give: the mode's response at the term's frequency W (rad/s, > 0) to an input of amplitude `in`
   (mm, um: as given); held over each microstep (delay half a step: hold_s) */
static void fs_expect(double hz, double z, double W, double in, double hold_s, bool backwards, double *amp, double *phase_deg)
{
    double w = 2 * M_PI * hz, re = w * w - W * W, im = 2 * z * w * W;
    double mag = w * w / hypot(re, im), arg = -atan2(im, re);       /* H's phase: lags */

    *amp = in * mag;
    /* the input sin(+-W t + phi): a lag of H, and the hold's, move it by -arg and -W hold (forwards) or the other way */
    *phase_deg = (backwards ? -arg + W * hold_s : arg - W * hold_s) * 180 / M_PI;
}

static void test_fieldshaper(void)
{
    /* the driver's counter and table */
    {
        int m = 0, k, a, b, top = 0;

        for (k = 0; k < 64; k++) {
            m = fs_mscnt_step(m, 4, false, false);
        }
        CHECK(m == 0, "MSCNT: 64 pulses at 16 microsteps (MRES 4) are one electrical turn, up while DIR is low (%d)", m);
        m = fs_mscnt_step(0, 4, true, false);
        CHECK(m == 1024 - 16 && fs_mscnt_step(0, 4, true, true) == 16 && fs_mscnt_step(0, 0, false, false) == 1 &&
              fs_mscnt_step(0, 8, false, false) == 256,
              "MSCNT: down while DIR is high (%d), shaft turns it round, 2^MRES a pulse", m);
        fs_mscuract(0, &a, &b);
        CHECK(a >= 0 && a <= 2 && b == 247, "MSCURACT at MSCNT 0: CUR_A %d, CUR_B %d (the sine table's start: 0 and 247)", a, b);
        fs_mscuract(256, &a, &b);
        CHECK(a == 247 && b <= 0 && b >= -2, "MSCURACT at 256: CUR_A %d, CUR_B %d", a, b);
        fs_mscuract(768, &a, &b);
        CHECK(a == -247 && fs_mscuract(768, NULL, NULL) == ((uint32_t)(a & 0x1ff) | (uint32_t)(b & 0x1ff) << 16),
              "MSCURACT at 768: CUR_A %d, 9-bit two's complement in the register", a);
        for (k = 0; k < 1024; k++) {
            fs_mscuract(k, &a, &b);
            top = MAX(top, abs(a) + abs(b) > 0 ? (int)lrint(hypot(a, b)) : 0);
        }
        CHECK(top <= 249 && top >= 246, "MSCURACT: the current vector's length stays at 248 (%d at most)", top);
    }
    /* the phase published for other chips: MSCNT follows from the count */
    {
        FsMotors mo;
        int m = 100, k;
        int64_t cnt = 5000;
        bool same = true;

        memset(&mo, 0, sizeof(mo));
        mo.inc[0] = -16;
        mo.off[0] = (int32_t)(((int64_t)m + 16 * cnt) & 1023);
        for (k = 0; k < 300; k++) {
            bool up = k < 200;

            m = fs_mscnt_step(m, 4, up, false);         /* (DIR high going up) */
            cnt += up ? 1 : -1;
            same &= fs_mscnt_at(&mo, 0, cnt) == m;
        }
        CHECK(same, "the electrical phase from the count, both ways, as the driver counts it");
    }
    /* known answers: a planted position error, a torque ripple, a belt's teeth and a fan's imbalance, found again */
    {
        static const struct {
            const char *what;
            int kind, per;
            double v, harmonic, amp, phase_deg, period_mm, hz;
        } k[] = {
            { "VFA 5 um at the electrical period, 100 mm/s (125 Hz, above the 52 Hz mode)", FS_POS, FS_PER_ELEC, 100, 1, 5, 30, 0, 0 },
            { "VFA 3 um, 4th harmonic (a full step), 10 mm/s (50 Hz, at the mode)", FS_POS, FS_PER_ELEC, 10, 4, 3, -60, 0, 0 },
            { "VFA 8 um, 2nd harmonic, 15 mm/s (37.5 Hz, below the mode)", FS_POS, FS_PER_ELEC, 15, 2, 8, 120, 0, 0 },
            { "a belt's teeth, 2 mm, 4 um at 90 mm/s (45 Hz)", FS_POS, FS_PER_MM, 90, 1, 4, 10, 2, 0 },
            { "torque ripple 2000 mm/s^2 at the electrical period, 40 mm/s (50 Hz)", FS_FORCE, FS_PER_ELEC, 40, 1, 2000, 45, 0, 0 },
            { "a fan's imbalance, 500 mm/s^2 at 80 Hz", FS_FORCE, FS_PER_FAN, 50, 1, 500, 0, 0, 80 },
        };
        int i;

        for (i = 0; i < (int)(sizeof(k) / sizeof(k[0])); i++) {
            FsRun r;
            FsDist *d = &r.p.d[0];
            double want, want_ph, W, in, hold = 1 / (k[i].v * 80) / 2;
            bool backwards = k[i].per == FS_PER_ELEC;

            memset(&r, 0, sizeof(r));
            r.v = k[i].v;
            r.hz = 52;
            r.damping = 0.07;
            r.settle_s = 0.6;
            r.span_s = 1.0;
            r.p.n = 1;
            d->kind = k[i].kind;
            d->per = k[i].per;
            d->motor = k[i].per == FS_PER_FAN ? -1 : 0;
            d->harmonic = k[i].harmonic;
            d->amp = k[i].amp;
            d->phase = k[i].phase_deg * M_PI / 180;
            d->period_mm = k[i].period_mm;
            d->hz = k[i].hz;
            d->plane[1][0] = d->plane[0][1] = 1;      /* (X feels the sine of its angle) */
            r.p.force = d->kind == FS_FORCE;
            r.p.fan = d->per == FS_PER_FAN;
            if (d->per == FS_PER_ELEC) {
                W = d->harmonic * 2 * M_PI * k[i].v * 80 * 16 / FS_MSCNT;
            } else if (d->per == FS_PER_MM) {
                W = d->harmonic * 2 * M_PI * k[i].v / d->period_mm;
            } else {
                W = d->harmonic * 2 * M_PI * d->hz;
                hold = 0;
            }
            /* a force f on a mode: as an input of f / w^2 (um: * 1000) */
            in = d->kind == FS_POS ? d->amp : d->amp / pow(2 * M_PI * r.hz, 2) * 1000;
            fs_expect(r.hz, r.damping, W, in, hold, backwards, &want, &want_ph);
            fs_run(&r, d->per == FS_PER_ELEC ? fs_ref_elec : d->per == FS_PER_MM ? fs_ref_mm : fs_ref_fan);
            /* (the position terms are in the deviation itself as well as through the mode: a steps mode's x
               follows u + du, the deviation is x less the stepped place without du - so what is measured is
               x's response, which is H times the input) */
            CHECK(fabs(r.amp - want) < 0.02 * want + 0.01 && fabs(fs_wrap_deg(r.phase_deg - want_ph)) < 2,
                  "known answer, %s: %.3f um at %.1f deg, the model's own response %.3f um at %.1f deg",
                  k[i].what, r.amp, r.phase_deg, want, want_ph);
        }
    }
    /* how a motor term goes with speed and direction (fs_term_size()): 16 microsteps, 80 a mm: 0.8 mm a period */
    {
        FsProfile p;
        FsMotors m;
        FsDist *d = &p.d[0];
        double dp, a, I = 1 / sqrt(1 + (200.0 / 150) * (200.0 / 150)), delta = asin(sin(15 * M_PI / 180) / I);

        memset(&p, 0, sizeof(p));
        memset(&m, 0, sizeof(m));
        m.steps_per_mm[0] = 80;
        m.inc[0] = -16;
        p.n = 1;
        p.speed = true;
        p.mot[0] = (FsMotorModel){ .friction_deg = 3, .drag_deg = 6, .corner_mms = 150, .lag_us = 50 };
        *d = (FsDist){ .kind = FS_POS, .per = FS_PER_ELEC, .motor = 0, .harmonic = 4, .amp = 2, .phase = 1 };
        m.v[0] = 200;
        a = fs_term_size(&p, d, &m, &dp);
        CHECK(a == 2 && dp == 0, "speed: a drive term is the same at 200 mm/s (%.3f um, %+.3f rad)", a, dp);
        d->source = FS_SRC_ROTOR;
        a = fs_term_size(&p, d, &m, &dp);
        CHECK(fabs(a - 2 / (I * cos(delta))) < 1e-9 && fabs(dp + 4 * delta) < 1e-9,
              "speed: a rotor term at +200 mm/s: load angle %.2f deg, %.3f um at %+.1f deg", delta * 180 / M_PI, a, dp * 180 / M_PI);
        m.v[0] = -200;
        a = fs_term_size(&p, d, &m, &dp);
        CHECK(fabs(a - 2 / (I * cos(delta))) < 1e-9 && fabs(dp - 4 * delta) < 1e-9, "speed: ... at -200 mm/s the other way (%+.1f deg)",
              dp * 180 / M_PI);
        m.v[0] = 0;
        m.dir[0] = -1;
        a = fs_term_size(&p, d, &m, &dp);
        CHECK(fabs(dp - 4 * 3 * M_PI / 180) < 1e-9 && fabs(a - 2 / cos(3 * M_PI / 180)) < 1e-9,
              "speed: ... standing after going down: friction's load angle alone (%+.2f deg)", dp * 180 / M_PI);
        d->source = FS_SRC_EMF;
        d->harmonic = 2;
        m.v[0] = 200;
        a = fs_term_size(&p, d, &m, &dp);
        CHECK(fabs(a - 4) < 1e-9 && fabs(dp + 2 * 2 * M_PI * 250 * 50e-6) < 1e-9, "speed: an EMF term at +200 mm/s: twice its size at 100, "
              "late by 50 us at 2 x 250 Hz (%+.2f deg)", dp * 180 / M_PI);
        m.v[0] = -200;
        a = fs_term_size(&p, d, &m, &dp);
        CHECK(fabs(a - 4) < 1e-9 && fabs(remainder(dp - M_PI - 2 * 2 * M_PI * 250 * 50e-6, 2 * M_PI)) < 1e-9,
              "speed: ... at -200 mm/s its sign turned and its lag the other way (%+.2f deg)", dp * 180 / M_PI);
        d->source = FS_SRC_DRIVE;
        d->moving = 1;
        a = fs_term_size(&p, d, &m, &dp);
        CHECK(a == 0, "speed: a term planted for going up only is not there going down");
        d->moving = 0;
        d->nspeed = 3;
        d->speed[0][0] = 10, d->speed[0][1] = 1, d->speed[0][2] = 170 * M_PI / 180;
        d->speed[1][0] = 50, d->speed[1][1] = 3, d->speed[1][2] = -170 * M_PI / 180;
        d->speed[2][0] = 150, d->speed[2][1] = 2, d->speed[2][2] = 0;
        m.v[0] = -30;
        a = fs_term_size(&p, d, &m, &dp);
        CHECK(fabs(a - 2) < 1e-9 && fabs(remainder(d->phase + dp - M_PI, 2 * M_PI)) < 1e-9,
              "speed: a planted table, half way from 10 to 50 mm/s: 2 um at 180 deg the short way round (%.3f, %+.1f)", a,
              (d->phase + dp) * 180 / M_PI);
        m.v[0] = 400;
        a = fs_term_size(&p, d, &m, &dp);
        CHECK(a == 2 && fabs(d->phase + dp) < 1e-9, "speed: ... held beyond its last point");
    }
    /* the speed a term goes with: a motor stepping at 80 steps a mm, every 125 us (100 mm/s), then down at 50 mm/s */
    {
        int64_t last = 0, t = 1000000000;
        double v = 0;
        int dir = 0, k;

        for (k = 0; k < 400; k++, t += 125000) {
            fs_speed_step(&last, &v, &dir, t, 1, 80);
        }
        CHECK(fabs(v - 100) < 0.01 && dir == 1, "speed: steps every 125 us at 80 a mm are 100 mm/s (%.3f)", v);
        for (k = 0; k < 400; k++, t += 250000) {
            fs_speed_step(&last, &v, &dir, t, -1, 80);
        }
        CHECK(fabs(v + 50) < 0.01 && dir == -1, "speed: ... and down every 250 us, -50 mm/s (%.3f)", v);
        fs_speed_step(&last, &v, &dir, t + 2000000000, 1, 80);
        CHECK(fabs(v) < 0.01, "speed: a step after two seconds standing is a start from rest (%.3f)", v);
    }
    /* known answer with the speed: a rotor term at 20 mm/s (H2: 50 Hz, at the mode), at its own size and phase there */
    {
        FsRun r;
        FsDist *d = &r.p.d[0];
        FsMotors m;
        double want, want_ph, dp, size, W;

        memset(&r, 0, sizeof(r));
        r.v = 20;
        r.hz = 52;
        r.damping = 0.07;
        r.settle_s = 0.6;
        r.span_s = 1.0;
        r.p.n = 1;
        r.p.speed = true;
        r.p.mot[0] = (FsMotorModel){ .friction_deg = 3, .drag_deg = 30, .corner_mms = 15 };
        *d = (FsDist){ .kind = FS_POS, .per = FS_PER_ELEC, .motor = 0, .harmonic = 2, .amp = 1.5, .phase = 40 * M_PI / 180,
                       .source = FS_SRC_ROTOR };
        memset(&m, 0, sizeof(m));
        m.steps_per_mm[0] = 80;
        m.inc[0] = -16;
        m.v[0] = 20;
        size = fs_term_size(&r.p, d, &m, &dp);
        W = 2 * 2 * M_PI * 20 / 0.8;
        fs_expect(r.hz, r.damping, W, size, 1 / (20.0 * 80) / 2, true, &want, &want_ph);
        fs_run(&r, fs_ref_elec);
        want_ph += dp * 180 / M_PI;                 /* (the reference is the planted phase: dp on top) */
        CHECK(fabs(r.amp - want) < 0.02 * want + 0.01 && fabs(fs_wrap_deg(r.phase_deg - want_ph)) < 2,
              "known answer, a rotor term at 20 mm/s (load angle %.1f deg): %.3f um at %.1f deg, the model's %.3f um at %.1f deg",
              -dp / 2 * 180 / M_PI, r.amp, r.phase_deg, want, want_ph);
    }
    /* the driver's view of the motion (fs_drv_motion()): a TMC2209 at 12 MHz, 16 microsteps, spreadCycle */
    {
        FsDrvRegs r = { .gconf = 1 << 2, .ihold_irun = 8 << 16 | 20 << 8 | 10, .tpowerdown = 20, .mres = 4, .fclk = 12e6 };
        uint32_t st, ts;

        st = fs_drv_motion(&r, &ts);
        CHECK(st == (1u << 31 | 10 << 16) && ts == 0xfffff, "driver: before any step, standing, hold current (%08x, TSTEP %u)", st, ts);
        r.stepped = true;
        r.gap_ns = 125000;                          /* 100 mm/s at 80 steps a mm */
        r.since_ns = 50000;
        st = fs_drv_motion(&r, &ts);
        CHECK(st == 20u << 16 && ts == 93, "driver: moving in spreadCycle: not standing, not stealthChop, run current (%08x, TSTEP %u)",
              st, ts);
        r.gconf = 0;                                /* stealthChop, switching to spreadCycle above TSTEP 200 */
        r.tpwmthrs = 200;
        st = fs_drv_motion(&r, NULL);
        CHECK(st == 20u << 16, "driver: stealthChop set, but faster than TPWMTHRS: spreadCycle (%08x)", st);
        r.gap_ns = 500000;                          /* 25 mm/s: TSTEP 375 */
        st = fs_drv_motion(&r, &ts);
        CHECK(st == (1u << 30 | 20u << 16) && ts == 375, "driver: ... slower than TPWMTHRS: stealthChop (%08x, %u)", st, ts);
        r.since_ns = 100000000;                     /* 100 ms after the last step: past 2^20 clocks, still in TPOWERDOWN */
        st = fs_drv_motion(&r, &ts);
        CHECK(st == (1u << 31 | 1u << 30 | 20u << 16) && ts == 0xfffff, "driver: standing still, the run current kept (%08x)", st);
        r.since_ns = (int64_t)(((1 << 20) + 20.0 * (1 << 18) + 3.5 * 8 * (1 << 18)) / 12e6 * 1e9);
        st = fs_drv_motion(&r, NULL);
        CHECK((st >> 16 & 31) == 16, "driver: then down a step every IHOLDDELAY x 2^18 clocks (%u after 3.5 delays)", st >> 16 & 31);
        r.since_ns = 5000000000;
        st = fs_drv_motion(&r, NULL);
        CHECK((st >> 16 & 31) == 10, "driver: ... to the hold current (%u)", st >> 16 & 31);
        r.tmc2240 = true;                           /* a TMC2240: en_pwm_mode, stealth in bit 14 */
        r.gconf = 1 << 2;
        r.tpwmthrs = 0;
        r.since_ns = 1000;
        st = fs_drv_motion(&r, NULL);
        CHECK(st == (1u << 14 | 20u << 16), "driver: a TMC2240 with en_pwm_mode moving: stealthChop in its bit 14 (%08x)", st);
    }
}
