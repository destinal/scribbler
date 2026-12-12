/*
 * ---- FieldShaper's part in the emulator (printer_boards.c includes this after BoardState) ----
 * The pure arithmetic is in fieldshaper_model.c.inc.  Here:
 *   - each stepper driver's MSCNT, counted at each step pulse (fs_step()) and answered to the firmware
 *     (fs_driver_reg()); the stepping chip publishes how MSCNT goes with the motor's count (World.fs_phase), so
 *     that a model on another chip knows each motor's electrical phase;
 *   - the disturbances in the motion the models follow (fs_place(), fs_segment(), fs_jump(), fs_mean());
 *   - the sensor's timing (fs_period(), fs_sensor_shift());
 *   - the export beside a vibration recording ("vib" property "export STEM T0 [head_us=N]"; host: vib.rs).
 *
 * The export: in each chip's emulator, STEM-chipN.fsx.  A header (32 bytes: "SCRIBBLER-FSX" and three NULs, u32
 * version 1, u32 record size 32, u32 length of a JSON text, u32 0; then the JSON, padded with spaces to a
 * multiple of 32), then records of 32 bytes, little-endian, in the order they were made.  Each begins with i64
 * t (ns, the printer's shared clock: clock_shared_now(), the logic analyzer's) and u8 kind:
 *   1 STEP   u8 motor (0 X/A, 1 Y/B, 2 Z, 3 E), u16 flags (bit 0 DIR high, bit 1 the count went up, bit 2 the count
 *            did not change: held by the frame or a dock, bit 3 MSCNT is a driver's), u16 MSCNT after the pulse,
 *            i16 CUR_A, i64 the motor's count after it (microsteps), i16 CUR_B, u16 MSCNT's change per pulse
 *            (2^MRES), f32 the motor's own position error after it (um; the profile's terms, 0 without).
 *   2 SAMPLE u8 sensor (the printer's accelerometer number), i16 x, y, z: what the chip made (noise and offsets
 *            in), on the printer's axes (as the -accel- CSV's raw), f32 x, y, z: the same without noise and
 *            offsets (mm/s^2, gravity in), f32 mm/s^2 per raw unit.  t: the time of the motion it stands for
 *            (the middle of the interval it averages over; its instant with accel_exact).
 *   3 READ   u8 sensor, u16 0, u32 0, i64 the SAMPLE's t, i16 x, y, z as read, u16 0.  t: when the firmware
 *            took it out of the chip.  A SAMPLE without a READ was lost (the chip's queue ran over).
 *   4 HEAD   u8 0, u16 the time factor (%), f32 X, f32 Y (mm, where the steps put the head), f32 dev X,
 *            f32 dev Y (um: the true head less that: the modes and the position terms), f32 Z (mm), f32 0.
 *   5 CLOCK  u8 chip, u16 0, u32 the chip's clock (Hz), u64 its cycle counter (DWT CYCCNT, 64 bits: what
 *            Klipper's clock for that chip counts), i64 this emulator's own virtual time (ns).
 * Every 100 ms a CLOCK record, and one at the start and the end.
 */

static int pin_get(BoardState *s, int pin);
static bool pin_here(BoardState *s, int pin);
static double coordinate(BoardState *s, int axis);
static bool xyh_clock(BoardState *s, int64_t *t);
static const char *accel_kind(struct Accel *a);
static double accel_lsb(struct Accel *a);
static bool vib_steps_here(BoardState *s);
static void follow_start(ResFollow *a);
static void follow_advance(ResFollow *a, double *out);
static void vib_json_path(GString *o, const char *path);

#define TMC_GCONF       0x00
#define TMC_TSTEP       0x12
#define TMC_MSCNT       0x6a
#define TMC_MSCURACT    0x6b
#define FS_SUB_NS       (20 * SCALE_US)        /* a fan's force: sub-steps of the model */
#define FS_CLOCK_NS     (100 * SCALE_MS)
#define FS_REC          32

typedef struct FsExport {
    FILE *f;
    char *path;
    int64_t t0;
    uint64_t recs, steps, samples, reads, heads;
    QEMUTimer *clock_timer, *head_timer;
    int64_t head_ns;
    ResFollow fol[NACCEL + 1];
    int nfol, of_axis[2];
} FsExport;

static int fs_mscnt[NDRIVER];           /* each driver's MSCNT (this emulator's drivers) */
static int64_t fs_drv_step[NDRIVER];    /* ... the time of its last step pulse (this emulator's, ns; 0: none yet) */
static int64_t fs_drv_gap[NDRIVER];     /* ... and the time from the one before (0: none) */
static int64_t fs_x_last[4];            /* each motor's last step and its speed, for the export's position errors */
static double fs_x_v[4];
static int fs_x_dir[4];
static FsExport *fs_x;                  /* the export, while it writes */

/* the profile whose terms the motors have: the first accelerometer's that has any (NULL: none) */
static const FsProfile *fs_profile(BoardState *s)
{
    int i;

    for (i = 0; i < NACCEL; i++) {
        if (s->d->accel[i].res.fs) {
            return s->d->accel[i].res.fs;
        }
    }
    return NULL;
}

/* ---- the drivers' electrical phase ---- */

/* MRES: from CHOPCONF where the driver takes it from there (a TMC2209's GCONF.mstep_reg_select; an SPI driver
   always), else its MS1/MS2 pins - taken as both low: 8 microsteps */
static int fs_mres(const Driver *d)
{
    if (d->version == 0x40 || (d->reg[TMC_GCONF] >> 7 & 1)) {
        return MIN(8, d->reg[CHOPCONF] >> 24 & 15);
    }
    return 5;
}

static bool fs_shaft(const Driver *d)
{
    return d->reg[TMC_GCONF] >> (d->version == 0x40 ? 4 : 3) & 1;
}

/* a read of MSCNT or MSCURACT; false: another register */
static bool fs_driver_reg(Driver *d, int reg, uint32_t *v)
{
    int i = d - d->board->driver;

    if (i < 0 || i >= NDRIVER || (reg != TMC_MSCNT && reg != TMC_MSCURACT)) {
        return false;
    }
    *v = reg == TMC_MSCNT ? (uint32_t)fs_mscnt[i] : fs_mscuract(fs_mscnt[i], NULL, NULL);
    return true;
}

/*
 * What the driver says of its motor (fs_drv_motion()): TSTEP, and DRV_STATUS's stst, stealth and CS_ACTUAL, from the
 * time since its last step pulse and the gap before that, as the chip measures them with its own clock (a TMC2209's
 * 12 MHz, a TMC2240's 12.5 MHz).  tstep, drv_status: NULL for none.
 */
static void fs_driver_motion(Driver *d, uint32_t *tstep, uint32_t *drv_status)
{
    int i = d - d->board->driver;
    bool spi = d->version == 0x40;
    FsDrvRegs r = {
        .gconf = d->reg[TMC_GCONF], .ihold_irun = d->reg[0x10], .tpowerdown = d->reg[0x11], .tpwmthrs = d->reg[0x13],
        .mres = fs_mres(d), .fclk = spi ? 12.5e6 : 12e6, .tmc2240 = spi,
    };
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint32_t t, st;

    if (i >= 0 && i < NDRIVER && fs_drv_step[i]) {
        r.since_ns = MAX(0, now - fs_drv_step[i]);
        r.gap_ns = fs_drv_gap[i];
        r.stepped = true;
    }
    st = fs_drv_motion(&r, &t);
    if (tstep) {
        *tstep = t;
    }
    if (drv_status) {
        *drv_status = st;
    }
}

/* the motors as the terms need them, with the electrical phases the stepping chips published */
static void fs_motors(BoardState *s, FsMotors *m)
{
    int i;

    memset(m, 0, sizeof(*m));
    m->corexy = s->d->corexy;
    for (i = 0; i < 4; i++) {
        int64_t p = __atomic_load_n(&s->w->fs_phase[i], __ATOMIC_ACQUIRE);

        m->steps_per_mm[i] = s->axis[i].steps_per_mm;
        m->off[i] = (int32_t)(p & 0xffffffff);
        m->inc[i] = (int32_t)(p >> 32);
    }
}

static void fs_le16(uint8_t *p, uint16_t v)
{
    p[0] = v;
    p[1] = v >> 8;
}

static void fs_le32(uint8_t *p, uint32_t v)
{
    fs_le16(p, v);
    fs_le16(p + 2, v >> 16);
}

static void fs_le64(uint8_t *p, uint64_t v)
{
    fs_le32(p, v);
    fs_le32(p + 4, v >> 32);
}

static void fs_lef(uint8_t *p, float v)
{
    uint32_t u;

    memcpy(&u, &v, 4);
    fs_le32(p, u);
}

static void fs_put(uint8_t *r, int64_t t, int kind, int src)
{
    fs_le64(r, t);
    r[8] = kind;
    r[9] = src;
    if (fwrite(r, 1, FS_REC, fs_x->f) == FS_REC) {
        fs_x->recs++;
    }
}

/*
 * A step pulse of an axis' motor has been taken (axis_step(): the count is `was` before it): its driver's MSCNT
 * on by one pulse, the phase published where it no longer follows from the count, and the export's STEP.
 */
static void fs_step(BoardState *s, int axis, bool up, int64_t was)
{
    const Axis *a = &s->axis[axis];
    int64_t now = s->w->pos[axis];
    bool dir_high = up != a->dir_low_is_up, counted = false;
    int mscnt = 0, step = 0;

    if (fs_x && axis < 4) {
        /* (only the export's position errors use it: nothing a step while no export runs) */
        fs_speed_step(&fs_x_last[axis], &fs_x_v[axis], &fs_x_dir[axis], clock_shared_now(), now - was, a->steps_per_mm);
    }
    if (a->driver >= 0 && a->driver < NDRIVER) {
        int64_t t = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        fs_drv_gap[a->driver] = fs_drv_step[a->driver] ? t - fs_drv_step[a->driver] : 0;
        fs_drv_step[a->driver] = t;
    }
    if (a->driver >= 0 && a->driver < NDRIVER && axis < 4) {
        Driver *d = &s->driver[a->driver];
        bool shaft = fs_shaft(d);
        int32_t inc;
        FsMotors m;

        step = 1 << fs_mres(d);
        mscnt = fs_mscnt[a->driver] = fs_mscnt_step(fs_mscnt[a->driver], fs_mres(d), dir_high, shaft);
        counted = true;
        /* the count up (the direction pin as it is for "up") moves MSCNT by inc */
        inc = (!a->dir_low_is_up != shaft) ? -step : step;
        m.off[axis] = (int32_t)(__atomic_load_n(&s->w->fs_phase[axis], __ATOMIC_RELAXED) & 0xffffffff);
        m.inc[axis] = (int32_t)(__atomic_load_n(&s->w->fs_phase[axis], __ATOMIC_RELAXED) >> 32);
        if (m.inc[axis] != inc || fs_mscnt_at(&m, axis, now) != mscnt) {
            int64_t off = ((int64_t)mscnt - (int64_t)inc * now) & (FS_MSCNT - 1);

            __atomic_store_n(&s->w->fs_phase[axis], (int64_t)((uint64_t)(uint32_t)off | (uint64_t)(uint32_t)inc << 32), __ATOMIC_RELEASE);
        }
    }
    if (fs_x) {
        uint8_t r[FS_REC] = { 0 };
        int cur_a = 0, cur_b = 0;
        int64_t cnt[4] = { s->w->pos[0], s->w->pos[1], s->w->pos[2], s->w->pos[3] };
        const FsProfile *p = fs_profile(s);
        double err = 0;
        FsMotors m;

        if (counted) {
            fs_mscuract(mscnt, &cur_a, &cur_b);
        }
        if (p) {
            fs_motors(s, &m);
            memcpy(m.v, fs_x_v, sizeof(m.v));
            memcpy(m.dir, fs_x_dir, sizeof(m.dir));
            err = fs_motor_error(p, &m, axis, cnt);
        }
        fs_le16(r + 10, (dir_high ? 1 : 0) | (now > was ? 2 : 0) | (now == was ? 4 : 0) | (counted ? 8 : 0));
        fs_le16(r + 12, mscnt);
        fs_le16(r + 14, (uint16_t)(int16_t)cur_a);
        fs_le64(r + 16, now);
        fs_le16(r + 24, (uint16_t)(int16_t)cur_b);
        fs_le16(r + 26, step);
        fs_lef(r + 28, err);
        fs_put(r, clock_shared_now(), 1, axis);
        fs_x->steps++;
    }
}

/* ---- the disturbances in a model's motion (ResFollow) ---- */

/* the counts of all four motors: X and Y as the follower has them (its history), Z and E as they are now */
static void fs_counts(ResFollow *a, const int64_t *cnt, int64_t *all)
{
    all[0] = cnt[0];
    all[1] = cnt[1];
    all[2] = a->board->w->pos[AXIS_Z];
    all[3] = a->board->w->pos[AXIS_E];
}

/* follow_place(): the position terms added to the stepped place u (mm), the motors' forces kept for the segments */
static void fs_place(ResFollow *a, const int64_t *cnt, double *u)
{
    const FsProfile *p = a->prof.fs;
    int64_t all[4];
    FsMotors m;

    if (!p || !p->n) {
        return;
    }
    fs_motors(a->board, &m);
    m.v[0] = a->fs.v[0];
    m.v[1] = a->fs.v[1];
    m.dir[0] = a->fs.dir[0];
    m.dir[1] = a->fs.dir[1];
    fs_counts(a, cnt, all);
    fs_terms(p, &m, all, 0, 0, FS_NO_FANS, a->fs.du, p->force ? a->fs.f : NULL);
    u[0] += a->fs.du[0];
    u[1] += a->fs.du[1];
}

/* follow_advance(): X's or Y's motor (i) has stepped at t (ns), its count moved by delta - its speed for the terms */
static void fs_moved(ResFollow *a, int i, int64_t t, int64_t delta)
{
    if (!a->prof.fs || !a->prof.fs->speed) {
        return;                             /* (no term goes with speed: nothing a step) */
    }
    fs_speed_step(&a->fs.step_t[i], &a->fs.v[i], &a->fs.dir[i], t, delta, a->board->axis[i].steps_per_mm);
}

/* a fan's force at shared time t (ns), added to the motors' (a->fs.f) */
static void fs_force_at(ResFollow *a, int64_t t, double *f)
{
    const FsProfile *p = a->prof.fs;
    double fan[3];
    int j;

    memcpy(f, a->fs.f, sizeof(a->fs.f));
    if (p->fan) {
        fs_terms(p, NULL, NULL, t / 1e9, (uint32_t)qatomic_read(&a->board->w->fan_run), FS_FANS, NULL, fan);
        for (j = 0; j < 3; j++) {
            f[j] += fan[j];
        }
    }
}

/* res_segment() of follow_advance(): from shared time t0 to t1 (ns), with the profile's forces */
static void fs_segment(ResFollow *a, const ResCoef *c, int64_t t0, int64_t t1, const double *u)
{
    double f0[3], f1[3], u0[3], uu[3];
    int64_t t;
    int j;

    if (!a->prof.fs || !a->prof.fs->force) {
        res_segment(&a->prof, c, &a->rs, (t1 - t0) / 1e9, u);
        return;
    }
    fs_force_at(a, t0, f0);
    if (!a->prof.fs->fan) {
        fs_res_segment(&a->prof, c, &a->rs, (t1 - t0) / 1e9, u, f0, f0);
        return;
    }
    memcpy(u0, a->rs.u, sizeof(u0));
    for (t = t0; t < t1;) {
        int64_t e = MIN(t1, t + FS_SUB_NS);

        for (j = 0; j < 3; j++) {
            uu[j] = u0[j] + (u[j] - u0[j]) * (e - t0) / (double)(t1 - t0);
        }
        fs_force_at(a, e, f1);
        fs_res_segment(&a->prof, c, &a->rs, (e - t) / 1e9, uu, f0, f1);
        memcpy(f0, f1, sizeof(f0));
        t = e;
    }
}

/* res_jump() of follow_advance(): with the motors' forces at the new counts (fs_place() has them) */
static void fs_jump(ResFollow *a, const ResCoef *c, const double *u)
{
    if (!a->prof.fs || !a->prof.fs->force) {
        res_jump(&a->prof, c, &a->rs, u);
        return;
    }
    fs_res_jump(&a->prof, c, &a->rs, u, a->fs.f);
}

/* the reading at the end of follow_advance(): the mean over its interval, or (accel_exact) the instant's */
static void fs_mean(ResFollow *a, const ResCoef *c, const double *v0, double span_s, double *out)
{
    if (a->fs.point) {
        double f[3] = { 0, 0, 0 };

        if (a->prof.fs && a->prof.fs->force) {
            fs_force_at(a, a->res_t, f);
        }
        fs_res_now(&a->prof, c, &a->rs, f, out);
        return;
    }
    res_mean(&a->prof, c, &a->rs, v0, span_s, out);
}

/* the head's deviation from where the steps put it (res_deviation()), the position terms in */
/* the stepped place along axis j (mm) without the planted terms fs_place() adds to u: what the recorders write as the
   place, with fs_deviation() as the deviation from it */
static double fs_stepped(const ResFollow *a, int j)
{
    return a->rs.u[j] - a->fs.du[j];
}

static void fs_deviation(ResFollow *a, const ResCoef *c, double *out)
{
    int j;

    res_deviation(&a->prof, c, &a->rs, out);
    for (j = 0; j < 3; j++) {
        out[j] += a->fs.du[j];
    }
}

/* ---- the sensor's timing ---- */

/* the chip's time from one measurement to the next: its rate off by the profile's error (not with accel_exact) */
static int fs_period(struct Accel *a, int period)
{
    const FsProfile *p = a->f.prof.fs;

    if (!period || !p || !p->odr_ppm || a->board->d->accel_exact) {
        return period;
    }
    return (int)lrint(period / (1 + p->odr_ppm * 1e-6));
}

/* before a measurement: how much earlier than its time the motion is taken (the filter's delay, the jitter) */
static void fs_sensor_shift(struct Accel *a)
{
    const FsProfile *p = a->f.prof.fs;

    a->f.fs.point = a->board->d->accel_exact;
    a->f.fs.shift_ns = 0;
    if (p && !a->f.fs.point) {
        a->f.fs.shift_ns = (int64_t)llrint(p->delay_ns + (p->jitter_ns ? p->jitter_ns * res_gauss(&a->rng) : 0));
    }
}

/* the time a measurement stands for, on the shared clock: the middle of its interval (accel_exact: its instant) */
static int64_t fs_sample_time(struct Accel *a, int64_t clock_now, int period)
{
    return clock_now - a->f.fs.shift_ns - (a->f.fs.point ? 0 : period / 2);
}

/* ---- the export ---- */

/* a measurement made: what the chip holds (e, its own axes) and what it would without noise (acc, the printer's) */
static void fs_sample(struct Accel *a, const double *acc, const int16_t *e, int64_t t)
{
    BoardState *s = a->board;
    uint8_t r[FS_REC] = { 0 };
    int i;

    if (!fs_x) {
        return;
    }
    for (i = 0; i < 3; i++) {
        int m = a->d->map[i];

        if (m && abs(m) <= 3) {
            fs_le16(r + 10 + 2 * (abs(m) - 1), (uint16_t)(int16_t)(m < 0 ? -e[i] : e[i]));
        }
        fs_lef(r + 16 + 4 * i, acc[i]);
    }
    fs_lef(r + 28, accel_lsb(a) / (a->d->lis2dw ? 4 : 1));
    fs_put(r, t, 2, a - s->accel);
    fs_x->samples++;
}

/* the firmware takes a measurement out (accel_log()): v as read, on the chip's axes; t: its SAMPLE's time */
static void fs_read(struct Accel *a, const int16_t *v, int64_t t)
{
    BoardState *s = a->board;
    uint8_t r[FS_REC] = { 0 };
    int i;

    if (!fs_x) {
        return;
    }
    fs_le64(r + 16, t);
    for (i = 0; i < 3; i++) {
        int m = a->d->map[i];

        if (m && abs(m) <= 3) {
            fs_le16(r + 24 + 2 * (abs(m) - 1), (uint16_t)(int16_t)(m < 0 ? -v[i] : v[i]));
        }
    }
    fs_put(r, clock_shared_now(), 3, a - s->accel);
    fs_x->reads++;
}

static void fs_clock_record(BoardState *s)
{
    GD32State *mcu = &s->mcu[s->chip];
    uint8_t r[FS_REC] = { 0 };

    fs_le32(r + 12, mcu->hz);
    fs_le64(r + 16, gd32_cycles(mcu) + mcu->cyc_offset);
    fs_le64(r + 24, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    fs_put(r, clock_shared_now(), 5, s->chip);
}

static void fs_clock_tick(void *opaque)
{
    BoardState *s = opaque;

    if (fs_x) {
        fs_clock_record(s);
        fflush(fs_x->f);
        timer_mod(fs_x->clock_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + FS_CLOCK_NS);
    }
}

/* the head as the model has it (the emulator that steps X): the same models as the vibration recorder's */
static void fs_head_tick(void *opaque)
{
    BoardState *s = opaque;
    FsExport *x = fs_x;
    double dev[NACCEL + 1][3], mean[3];
    uint8_t r[FS_REC] = { 0 };
    int64_t t = 0;
    int i, k;

    if (!x) {
        return;
    }
    for (i = 0; i < x->nfol; i++) {
        ResFollow *f = &x->fol[i];
        ResCoef c[RES_MODES];

        follow_advance(f, mean);
        for (k = 0; k < f->prof.n; k++) {
            res_coef(&f->prof.m[k], f->rs.u[0], f->rs.u[1], &c[k]);
        }
        fs_deviation(f, c, dev[i]);
        t = f->res_t;
    }
    fs_le16(r + 10, MAX(s->w->lag_pct, 100));
    fs_lef(r + 12, fs_stepped(&x->fol[x->of_axis[0]], 0));
    fs_lef(r + 16, fs_stepped(&x->fol[x->of_axis[1]], 1));
    fs_lef(r + 20, dev[x->of_axis[0]][0] * 1000);
    fs_lef(r + 24, dev[x->of_axis[1]][1] * 1000);
    fs_lef(r + 28, coordinate(s, AXIS_Z));
    fs_put(r, t, 4, 0);
    x->heads++;
    {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        timer_mod(x->head_timer, now - now % x->head_ns + x->head_ns);
    }
}

/* the models of the head: each axis from the first accelerometer that feels it, else the model's default (vib_start()'s choice) */
static void fs_head_models(BoardState *s, FsExport *x)
{
    static const bool both[2] = { true, true };
    int i, j;

    x->of_axis[0] = x->of_axis[1] = -1;
    for (i = 0; i < NACCEL; i++) {
        const AccelDesc *d = &s->d->accel[i];
        ResFollow *f = &x->fol[x->nfol];

        if (d->cs == NOPIN || !(d->feels[0] || d->feels[1])) {
            continue;
        }
        f->board = s;
        f->head = d->head;
        if (d->res.n) {
            f->prof = d->res;
        } else {
            res_default(&f->prof, d->hz, d->feels);
            f->prof.fs = d->res.fs;
        }
        for (j = 0; j < 2; j++) {
            if (x->of_axis[j] < 0 && d->feels[j]) {
                x->of_axis[j] = x->nfol;
            }
        }
        x->nfol++;
    }
    if (x->of_axis[0] < 0 || x->of_axis[1] < 0) {
        ResFollow *f = &x->fol[x->nfol];
        bool feels[2] = { x->of_axis[0] < 0, x->of_axis[1] < 0 };

        f->board = s;
        f->head = -1;
        res_default(&f->prof, RES_DEFAULT_HZ, x->nfol ? feels : both);
        for (j = 0; j < 2; j++) {
            x->of_axis[j] = x->of_axis[j] < 0 ? x->nfol : x->of_axis[j];
        }
        x->nfol++;
    }
    for (i = 0; i < x->nfol; i++) {
        follow_start(&x->fol[i]);
    }
}

static void fs_export_stop(BoardState *s)
{
    FsExport *x = fs_x;

    if (!x) {
        return;
    }
    fs_clock_record(s);
    fs_x = NULL;
    timer_free(x->clock_timer);
    if (x->head_timer) {
        timer_free(x->head_timer);
    }
    fclose(x->f);
    fprintf(stderr, "export %s: %" PRIu64 " records (%" PRIu64 " steps, %" PRIu64 " samples, %" PRIu64 " reads, %" PRIu64 " head)\n",
            x->path, x->recs, x->steps, x->samples, x->reads, x->heads);
    g_free(x->path);
    g_free(x);
}

/* "export STEM T0 [head_us=N]": STEM-chipN.fsx; T0 the recording's first line (shared clock, ns) */
static bool fs_export_start(BoardState *s, const char *args, Error **errp)
{
    g_autofree char *stem = g_strdup(args);
    const FsProfile *fp = fs_profile(s);
    char *sp, *end = NULL;
    GString *h;
    FsExport *x;
    int i, head_us = 1000;
    int64_t t0 = 0;
    uint8_t top[32] = "SCRIBBLER-FSX";
    bool first = true, ok = false;

    /* (the stem may hold spaces: T0 and the option are taken from the end) */
    while ((sp = strrchr(stem, ' '))) {
        if (g_str_has_prefix(sp + 1, "head_us=")) {
            head_us = atoi(sp + 9);
            *sp = 0;
            continue;
        }
        t0 = g_ascii_strtoll(sp + 1, &end, 10);
        ok = end && end != sp + 1 && !*end;
        *sp = 0;
        break;
    }
    if (!ok || !*stem || head_us < 50 || head_us > 1000000) {
        error_setg(errp, "vib: \"export STEM T0 [head_us=N]\" (N 50 to 1000000)");
        return false;
    }
    fs_export_stop(s);
    x = g_new0(FsExport, 1);
    x->path = g_strdup_printf("%s-chip%d.fsx", stem, s->chip);
    x->f = g_fopen(x->path, "wb");
    if (!x->f) {
        error_setg(errp, "vib: cannot write %s: %s", x->path, strerror(errno));
        g_free(x->path);
        g_free(x);
        return false;
    }
    setvbuf(x->f, NULL, _IOFBF, 1 << 20);
    x->t0 = t0;
    h = g_string_new(NULL);
    g_string_append_printf(h, "{\"format\": \"scribbler-fsx\", \"version\": 1, \"chip\": %d, \"t0_ns\": %" PRId64
                           ", \"clock\": \"shared\", \"chip_hz\": %u, \"corexy\": %s, ",
                           s->chip, t0, s->mcu[s->chip].hz, s->d->corexy ? "true" : "false");
    if (vib_steps_here(s)) {
        g_string_append_printf(h, "\"head_us\": %d, ", head_us);
    } else {
        g_string_append(h, "\"head_us\": null, ");
    }
    g_string_append(h, "\"motors\": [");
    for (i = 0; i < 4; i++) {
        const Axis *a = &s->axis[i];

        if (!pin_here(s, a->step_pin)) {
            continue;
        }
        g_string_append_printf(h, "%s{\"motor\": %d, \"axis\": \"%c\", \"steps_per_mm\": %.9g, \"driver\": %d, \"dir_low_is_up\": %s, "
                               "\"step_pin\": %d, \"dir_pin\": %d}",
                               first ? "" : ", ", i, "xyze"[i], a->steps_per_mm, a->driver, a->dir_low_is_up ? "true" : "false",
                               a->step_pin & 0xff, a->dir_pin == NOPIN ? -1 : a->dir_pin & 0xff);
        first = false;
    }
    g_string_append(h, "], \"sensors\": [");
    first = true;
    for (i = 0; i < NACCEL; i++) {
        if (s->accel[i].timer) {
            g_string_append_printf(h, "%s{\"sensor\": %d, \"kind\": \"%s\"}", first ? "" : ", ", i, accel_kind(&s->accel[i]));
            first = false;
        }
    }
    g_string_append_printf(h, "], \"disturbances\": %d, \"accel_exact\": %s}", fp ? fp->n : 0, s->d->accel_exact ? "true" : "false");
    while ((32 + h->len) % FS_REC) {
        g_string_append_c(h, ' ');
    }
    fs_le32(top + 16, 1);
    fs_le32(top + 20, FS_REC);
    fs_le32(top + 24, h->len);
    if (fwrite(top, 1, 32, x->f) != 32 || fwrite(h->str, 1, h->len, x->f) != h->len) {
        error_setg(errp, "vib: cannot write %s: %s", x->path, strerror(errno));
    }
    g_string_free(h, true);
    fs_x = x;
    fs_clock_record(s);
    x->clock_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, fs_clock_tick, s);
    timer_mod(x->clock_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + FS_CLOCK_NS);
    if (vib_steps_here(s)) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        x->head_ns = (int64_t)head_us * SCALE_US;
        fs_head_models(s, x);
        x->head_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, fs_head_tick, s);
        timer_mod(x->head_timer, now - now % x->head_ns + x->head_ns);
    }
    return true;
}

/* {"path", "records", "steps", "samples", "reads", "head"} while it writes, else null */
static void fs_export_status(GString *o)
{
    if (!fs_x) {
        g_string_append(o, "null");
        return;
    }
    g_string_append(o, "{\"path\": ");
    vib_json_path(o, fs_x->path);
    g_string_append_printf(o, ", \"records\": %" PRIu64 ", \"steps\": %" PRIu64 ", \"samples\": %" PRIu64 ", \"reads\": %" PRIu64
                           ", \"head\": %" PRIu64 "}", fs_x->recs, fs_x->steps, fs_x->samples, fs_x->reads, fs_x->heads);
}
