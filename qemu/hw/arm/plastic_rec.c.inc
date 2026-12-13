/*
 * ---- the plastic recorder (`scribbler plastic ID start`, the "plastic" property) ----
 * What the printed plastic is made from, for the host's model of it (host/core/src/plastic.rs):
 * every millisecond of the printer's time while anything moves, where the motors' steps put the
 * head (the stepped place), how far the resonance model's modes put it from there (the vibration
 * recorder's models and deviation, VibRec: vib_models()), and the extruder's count AT THE SAME
 * INSTANT, from its step-by-step history in the World (eh: the XYHistory pattern, written by the
 * emulator of the chip that steps E while a reader wants it).  It only looks: nothing of the
 * printer changes, and it is off unless asked.  Off, it costs one load at each step of E.
 *
 * Runs in the emulator whose chip steps X (as VibRec).  The extruder is often on another chip
 * (the K1's tool head board): its emulator may be a few milliseconds behind or ahead of this one,
 * so a record waits (in `pend`) until E's history has reached its time - E's writer adds its count
 * each millisecond besides its steps (plastic_tick_e()), so once an entry at or after the record's
 * time is there, every step up to it is - and at most PLASTIC_E_WAIT_MS; then it takes the best E
 * known and says so (PL_E_LATE).  Without a history at all (no shared World, or E's emulator from
 * before it): the count as it is now (PL_E_COUNT).
 *
 * The file: a 512-byte header (PlasticHeader), then a 32-byte record (PlasticRecord) for each
 * millisecond written, in the order of their times.  Milliseconds when nothing moved (the stepped
 * place, E and the deviation unchanged for PLASTIC_IDLE_MS) are not written: the host sees the gap.
 * All in the host's byte order (the header's `endian` says which).
 */
#define PLASTIC_MAGIC       "SCRBPLS1"
#define PLASTIC_VERSION     1
#define PLASTIC_PEND        128             /* records waiting for E's history */
#define PLASTIC_E_WAIT_MS   50              /* ... at most this long */
#define PLASTIC_IDLE_MS     100             /* records go on this long after the last change */
#define PLASTIC_STILL_MM    1e-5            /* a deviation under this (10 nm) is no change */

typedef struct PlasticRecord {
    uint32_t ms;                    /* since the recording's start (the header's t0), the printer's time */
    float ux, uy, uz;               /* the stepped place, mm (X and Y from the motors' counts at their steps' times); with docked tool heads the carried nozzle's (carried_head_off()) */
    float dx, dy;                   /* the model's deviation of the head from it, mm, along the printer's X and Y */
    int32_t e;                      /* the extruder's count, microsteps (the header's e_spm a millimetre) */
    int16_t hotend;                 /* the hot end's temperature, 0.1 C */
    uint8_t fan;                    /* World.fan_run: a bit for each fan with a speed signal that turns */
    uint8_t flags;                  /* PL_... */
} PlasticRecord;

enum {
    PL_E_HIST = 1,                  /* E from its history, at the record's time */
    PL_XY_HIST = 2,                 /* X and Y from their histories (else from the counts, linear in between) */
    PL_E_LATE = 4,                  /* E's history had not reached the record's time in PLASTIC_E_WAIT_MS: the last E known */
    PL_E_COUNT = 8,                 /* no history of E: its count when the record was made */
    PL_RESUMED = 16,                /* the first record after milliseconds not written (nothing moved) */
};

typedef struct PlasticMode {
    float hz, damping, drive_x, drive_y;
} PlasticMode;

typedef struct PlasticHeader {
    char magic[8];                  /* PLASTIC_MAGIC */
    uint32_t endian;                /* 0x01020304 as the host writes it */
    uint32_t version;               /* PLASTIC_VERSION */
    uint32_t rec_size;              /* sizeof(PlasticRecord) */
    uint32_t corexy;                /* the kinematics: 1 CoreXY, 0 the motors move X and Y themselves */
    double e_spm;                   /* the extruder's microsteps a millimetre (0: not known; rewritten when it is) */
    int64_t t0;                     /* record 0's time in the history's clock, ns */
    uint32_t nmodes[2];             /* the models that give X's and Y's deviation: their modes ... */
    PlasticMode mode[2][RES_MODES]; /* ... each one's frequency, damping and how X and Y drive it */
    uint8_t pad[512 - 48 - 2 * RES_MODES * sizeof(PlasticMode)];
} PlasticHeader;

QEMU_BUILD_BUG_ON(sizeof(PlasticRecord) != 32);
QEMU_BUILD_BUG_ON(sizeof(PlasticHeader) != 512);

typedef struct PlasticRec {
    FILE *f;
    char *path;
    QEMUTimer *timer;               /* each millisecond of the printer's time */
    VibRec m;                       /* the models (vib_models()); its file is not used */
    PlasticHeader h;
    PlasticRecord pend[PLASTIC_PEND];
    int64_t pend_t[PLASTIC_PEND];   /* each waiting record's time in the history's clock */
    int npend, first;
    uint32_t eh_seen;               /* the next entry of E's history to take */
    int64_t e_cnt;                  /* E's count as the history says it, up to the last record written */
    bool e_any;                     /* ... known */
    float was[5];                   /* the last record made: ux, uy, uz, dx, dy */
    int64_t e_was;                  /* ... and E's count now when it was made */
    uint32_t active_until;          /* records are written up to this ms */
    bool idle;                      /* the last millisecond was not written */
    uint64_t rows, ticks;
    int64_t cost_ns, rt0;           /* the host's time spent in plastic_tick(), and when recording began */
} PlasticRec;

static void vib_json_path(GString *o, const char *path);

static bool eh_writer;              /* this emulator's chip steps E: it writes E's history (World.eh) while a reader wants it */

/* E's count into its history, now */
static void plastic_e_note(BoardState *s)
{
    int64_t t;

    if (xyh_clock(s, &t)) {
        if (!eh_writer) {
            eh_writer = true;
            s->w->eh_spm = s->axis[AXIS_E].steps_per_mm;     /* (before the first entry: its readers see it after that) */
        }
        xyh_add(&s->w->eh, t, s->w->pos[AXIS_E]);
    }
}

/* E has stepped (axis_move()) */
static void plastic_e_step(BoardState *s)
{
    if (__atomic_load_n(&s->w->eh_want, __ATOMIC_RELAXED)) {
        plastic_e_note(s);
    }
}

/* every millisecond (lag_tick()): E's count, to say the history is there up to now */
static void plastic_tick_e(BoardState *s)
{
    if (__atomic_load_n(&s->w->eh_want, __ATOMIC_RELAXED) && (eh_writer || pin_here(s, s->axis[AXIS_E].step_pin))) {
        plastic_e_note(s);
    }
}

/* E's history taken up to time t (in order: t never goes back); true: it has reached t */
static bool plastic_e_at(PlasticRec *r, World *w, int64_t t)
{
    XYHistory *h = &w->eh;
    uint32_t n = __atomic_load_n(&h->n, __ATOMIC_ACQUIRE);
    int64_t te, pos;

    if (n - r->eh_seen > XYH_N - 16) {
        r->eh_seen = n - (XYH_N - 16);      /* (written over before this emulator came to it: from the oldest still there) */
    }
    while (xyh_get(h, r->eh_seen, &te, &pos) && te <= t) {
        r->e_cnt = pos;
        r->e_any = true;
        r->eh_seen++;
    }
    return xyh_reached(h, t);
}

static void plastic_header_spm(PlasticRec *r, World *w)
{
    double spm = __atomic_load_n(&w->eh.n, __ATOMIC_ACQUIRE) ? w->eh_spm : 0;
    long at;

    if (spm > 0 && spm != r->h.e_spm && (at = ftell(r->f)) >= 0) {
        r->h.e_spm = spm;
        if (!fseek(r->f, offsetof(PlasticHeader, e_spm), SEEK_SET)) {
            fwrite(&r->h.e_spm, sizeof(r->h.e_spm), 1, r->f);
        }
        fseek(r->f, at, SEEK_SET);
    }
}

/* the waiting records whose E is known (or that waited long enough) into the file; all of them: everything */
static void plastic_flush(BoardState *s, bool everything)
{
    PlasticRec *r = s->plastic;
    World *w = s->w;
    bool live = __atomic_load_n(&w->eh.n, __ATOMIC_ACQUIRE) != 0;

    while (r->npend) {
        PlasticRecord *p = &r->pend[r->first];
        int64_t t = r->pend_t[r->first];
        uint32_t newest = r->pend[(r->first + r->npend - 1) % PLASTIC_PEND].ms;

        if (!live) {
            p->e = (int32_t)w->pos[AXIS_E];
            p->flags |= PL_E_COUNT;
        } else if (plastic_e_at(r, w, t)) {
            p->e = (int32_t)r->e_cnt;
            p->flags |= PL_E_HIST;
        } else if (everything || newest - p->ms >= PLASTIC_E_WAIT_MS || r->npend == PLASTIC_PEND) {
            p->e = (int32_t)(r->e_any ? r->e_cnt : w->pos[AXIS_E]);
            p->flags |= PL_E_LATE;
        } else {
            break;
        }
        fwrite(p, sizeof(*p), 1, r->f);
        r->rows++;
        r->first = (r->first + 1) % PLASTIC_PEND;
        r->npend--;
        if (r->rows % 256 == 0) {
            plastic_header_spm(r, w);
            fflush(r->f);
        }
    }
}

static void plastic_tick(void *opaque)
{
    BoardState *s = opaque;
    PlasticRec *r = s->plastic;
    VibRec *m = &r->m;
    double mean[3], dev[NACCEL][3];
    int64_t c0 = get_clock(), t, e_now = s->w->pos[AXIS_E];
    ResFollow *fx, *fy;
    float now[5];
    bool moved = false;
    uint32_t ms;
    int i, k;

    for (i = 0; i < m->nfol; i++) {
        ResFollow *f = &m->fol[i];
        ResCoef c[RES_MODES];

        follow_advance(f, mean);
        for (k = 0; k < f->prof.n; k++) {
            res_coef(&f->prof.m[k], f->rs.u[0], f->rs.u[1], &c[k]);
        }
        fs_deviation(f, c, dev[i]);      /* (with any planted disturbance: fieldshaper.c.inc) */
    }
    fx = &m->fol[m->of_axis[0]];
    fy = &m->fol[m->of_axis[1]];
    t = fx->res_t;
    now[0] = fs_stepped(fx, 0);
    now[1] = fs_stepped(fy, 1);
    now[2] = fx->rs.u[2];
    {
        /* tool heads with docks: the plastic comes out of the carried head's nozzle, its offset from the carriage's point */
        const float *o = carried_head_off(s);

        if (o) {
            now[0] += o[0];
            now[1] += o[1];
            now[2] += o[2];
        }
    }
    now[3] = dev[m->of_axis[0]][0];
    now[4] = dev[m->of_axis[1]][1];
    ms = t > r->h.t0 ? (uint32_t)((t - r->h.t0 + SCALE_MS / 2) / SCALE_MS) : 0;
    for (i = 0; i < 5; i++) {
        moved |= i < 3 ? now[i] != r->was[i] : fabsf(now[i]) > PLASTIC_STILL_MM || fabsf(now[i] - r->was[i]) > PLASTIC_STILL_MM;
    }
    moved |= e_now != r->e_was;
    if (moved || !r->ticks) {
        r->active_until = ms + PLASTIC_IDLE_MS;
    }
    if (ms <= r->active_until) {
        PlasticRecord *p;

        if (r->npend == PLASTIC_PEND) {
            plastic_flush(s, false);    /* (full: the oldest goes with the best E known) */
        }
        p = &r->pend[(r->first + r->npend) % PLASTIC_PEND];
        memset(p, 0, sizeof(*p));
        p->ms = ms;
        p->ux = now[0];
        p->uy = now[1];
        p->uz = now[2];
        p->dx = now[3];
        p->dy = now[4];
        p->hotend = (int16_t)lrint(MAX(-3000.0, MIN(30000.0, s->w->temp[0] * 10)));
        p->fan = (uint8_t)s->w->fan_run;
        p->flags = (fx->res_hist && fy->res_hist ? PL_XY_HIST : 0) | (r->idle ? PL_RESUMED : 0);
        r->pend_t[(r->first + r->npend) % PLASTIC_PEND] = t;
        r->npend++;
        r->idle = false;
    } else {
        r->idle = true;
    }
    memcpy(r->was, now, sizeof(now));
    r->e_was = e_now;
    r->ticks++;
    plastic_flush(s, false);
    r->cost_ns += get_clock() - c0;
    timer_mod(r->timer, vib_next(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL)));
}

static void plastic_stop(BoardState *s)
{
    PlasticRec *r = s->plastic;

    if (r) {
        timer_free(r->timer);
        plastic_flush(s, true);
        plastic_header_spm(r, s->w);
        fclose(r->f);
        __atomic_sub_fetch(&s->w->eh_want, 1, __ATOMIC_RELEASE);
        g_free(r->path);
        g_free(r);
        s->plastic = NULL;
    }
}

static bool plastic_start(BoardState *s, const char *path, Error **errp)
{
    PlasticRec *r;
    int i, j;

    if (!vib_steps_here(s)) {
        error_setg(errp, "plastic: this chip does not step X");
        return false;
    }
    plastic_stop(s);
    r = g_new0(PlasticRec, 1);
    r->f = g_fopen(path, "wb");
    if (!r->f) {
        error_setg(errp, "plastic: cannot write %s: %s", path, strerror(errno));
        g_free(r);
        return false;
    }
    r->path = g_strdup(path);
    __atomic_add_fetch(&s->w->eh_want, 1, __ATOMIC_RELEASE);
    vib_models(s, &r->m);
    memcpy(r->h.magic, PLASTIC_MAGIC, 8);
    r->h.endian = 0x01020304;
    r->h.version = PLASTIC_VERSION;
    r->h.rec_size = sizeof(PlasticRecord);
    r->h.corexy = s->d->corexy;
    r->h.e_spm = __atomic_load_n(&s->w->eh.n, __ATOMIC_ACQUIRE) ? s->w->eh_spm : 0;
    if (r->h.e_spm <= 0) {
        r->h.e_spm = s->axis[AXIS_E].steps_per_mm;  /* (this chip's description of E, until E's own chip says) */
    }
    r->h.t0 = r->m.fol[r->m.of_axis[0]].res_t;
    for (j = 0; j < 2; j++) {
        const ResProfile *p = &r->m.fol[r->m.of_axis[j]].prof;

        r->h.nmodes[j] = p->n;
        for (i = 0; i < p->n && i < RES_MODES; i++) {
            r->h.mode[j][i] = (PlasticMode){ p->m[i].hz, p->m[i].damping, p->m[i].drive[0], p->m[i].drive[1] };
        }
    }
    fwrite(&r->h, sizeof(r->h), 1, r->f);
    r->rt0 = get_clock();
    s->plastic = r;
    r->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, plastic_tick, s);
    timer_mod(r->timer, vib_next(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL)));
    return true;
}

/*
 * {"steps_x", "recording", "path", "rows", "e_spm", "e_history" (E's history is written), "ticks", "cost_ns" (the host's
 *  time spent making the records), "real_ns" (the host's time since recording began), "e_history_entries" (E's history
 *  so far, recording or not)}
 */
static char *boards_get_plastic(Object *obj, Error **errp)
{
    BoardState *s = BOARDS_MACHINE(obj);
    PlasticRec *r = s->plastic;
    GString *o = g_string_new(NULL);

    g_string_append_printf(o, "{\"steps_x\": %s, \"recording\": %s, \"path\": ", vib_steps_here(s) ? "true" : "false",
                           r ? "true" : "false");
    if (r) {
        vib_json_path(o, r->path);
        g_string_append_printf(o, ", \"rows\": %" PRIu64 ", \"e_spm\": %g, \"e_history\": %s, \"ticks\": %" PRIu64
                               ", \"cost_ns\": %" PRId64 ", \"real_ns\": %" PRId64,
                               r->rows, r->h.e_spm, __atomic_load_n(&s->w->eh.n, __ATOMIC_ACQUIRE) ? "true" : "false",
                               r->ticks, r->cost_ns, get_clock() - r->rt0);
    } else {
        g_string_append(o, "null");
    }
    /* (E's history: written only while a reader wants it - 0 on a printer that has not recorded since it started) */
    g_string_append_printf(o, ", \"e_history_entries\": %u}", __atomic_load_n(&s->w->eh.n, __ATOMIC_ACQUIRE));
    return g_string_free(o, false);
}

static void boards_set_plastic(Object *obj, const char *value, Error **errp)
{
    BoardState *s = BOARDS_MACHINE(obj);

    if (g_str_has_prefix(value, "start ")) {
        plastic_start(s, value + 6, errp);
    } else if (!strcmp(value, "stop")) {
        plastic_stop(s);
    } else {
        error_setg(errp, "plastic: \"start PATH\" or \"stop\"");
    }
}
