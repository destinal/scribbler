/*
 * The filament path from a feed unit to a tool head, shared by the models of the units that feed a
 * head through a tube: Creality's CFS (creality_cfs.c) and the Bambu Lab AMS behind a Cortex Bridge
 * (klipper_sim_oams.c.inc).  Static functions in a file each model includes: no build change, and
 * each keeps its own copy.
 *
 * A unit has one outlet, behind its hub: the filament of one of its lanes (a slot, a bay) at a time is
 * beyond the hub (FpFil).  Its front end is `tip` mm past the hub, along the unit's tube to the head's
 * filament switch (`tube` mm), then the head: the extruder's gears, the cutter, the nozzle (FpPaths has
 * where each is, from the switch).  The unit's motor pushes or pulls it at the hub; past the gears the
 * extruder moves it.  The difference goes into the buffers: the unit's own (`buf`, up to FpPaths
 * `buffer` mm; the CFS has one, the AMS none) and a buffer in the tube before the head (the "xbuf": an
 * AFC buffer the user put in a CFS's tube, Bambu's buffer before an OpenAMS head), which takes it first.
 *
 * Units feeding one head join before it (`joint` mm before the switch: the CFS's joiner, OpenAMS's
 * splitter): one filament at a time past the joint.
 *
 * A filament whose spool has ended (run out, or taken out with it far in the tube): its other end, the
 * tail, leaves the lane's inlet `inlet` mm before the hub and is then moved only by what pulls it - the
 * unit's motor until the tail is past the hub, then the extruder alone; past the gears what is left is
 * the hot end's.  With `detach` set (the AMS), a filament whose tail is past the hub leaves the unit
 * (fp_detach()): it goes on as a loose piece, and the unit can load another lane behind it.  Without
 * (the CFS), the unit keeps it until its tail is through the gears.
 *
 * The filament is rigid: it does not stretch or buckle; the tubes have no friction.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef FILAMENT_PATH_C_INC
#define FILAMENT_PATH_C_INC

#define FP_PATHS    4                   /* heads the units of one model can feed */
#define FP_PIECES   8                   /* every unit's filament and the loose pieces, of one model */
#define FP_LOOSE    4                   /* loose pieces at most (with `detach`) */

/* the filament of a unit that is beyond its hub (or a loose piece) */
typedef struct FpFil {
    int out;                            /* the lane it is from; -1: none beyond the hub */
    double tip;                         /* its front end, mm past the hub */
    double buf;                         /* slack in the unit's own buffer */
    bool ended;                         /* its spool has ended: */
    double tail;                        /* ... its other end, mm past the hub (negative: still in the unit) */
    int path;                           /* the head it goes to */
    double tube;                        /* from the hub to that head's switch (0: FpPaths `tube`) */
    int hub;                            /* the unit's motor at the hub: 1 pushes, -1 pulls, 0 stands */
    int unit;                           /* whose (for the joint: pieces of one unit share its tube) */
} FpFil;

typedef struct FpPaths {
    double tube;                        /* a unit's tube to the head's switch, when it has none of its own */
    double buffer;                      /* mm of slack a unit's own buffer takes (0: none) */
    double gears, cutter, nozzle;       /* mm past the head's switch: the extruder's gears, the cutter's blade, the nozzle */
    double joint;                       /* mm before the switch where the units' tubes join */
    double inlet;                       /* mm from a lane's inlet (where a spool's end leaves it) to the hub */
    double xbuf_at;                     /* mm before the switch where a buffer in the tube sits */
    double xtravel[FP_PATHS];           /* its travel (0: none in that head's tube) */
    double xslack[FP_PATHS];            /* how far it is compressed (0 stretched .. xtravel) */
    double xrest;                       /* where it rests with no filament through it, as a part of its travel */
    bool detach;                        /* a filament whose tail is past the hub leaves its unit (see the head) */
    FpFil *fil[FP_PIECES];              /* the units' filaments (fp_add()), for the joint */
    int nfil;
    FpFil loose[FP_LOOSE];              /* loose pieces (out -1: none) */
} FpPaths;

static inline void fp_init(FpPaths *p)
{
    int i;

    for (i = 0; i < FP_LOOSE; i++) {
        p->loose[i].out = -1;
    }
    if (p->xrest <= 0) {
        p->xrest = 0.5;
    }
}

/* a unit's filament, known to the others for the joint */
static inline void fp_add(FpPaths *p, FpFil *f, int unit)
{
    f->unit = unit;
    if (p->nfil < FP_PIECES - FP_LOOSE) {
        p->fil[p->nfil++] = f;
    }
}

/* a unit's filament taken away with its unit (an AMS unplugged from the chain) */
static inline void fp_remove(FpPaths *p, FpFil *f)
{
    int i, j;

    for (i = 0; i < p->nfil; i++) {
        if (p->fil[i] == f) {
            for (j = i; j + 1 < p->nfil; j++) {
                p->fil[j] = p->fil[j + 1];
            }
            p->nfil--;
            return;
        }
    }
}

/* from the hub to the head's switch */
static inline double fp_tube(const FpPaths *p, const FpFil *f)
{
    return f->tube > 0 ? f->tube : p->tube;
}

/* ... to the extruder's gears */
static inline double fp_gears(const FpPaths *p, const FpFil *f)
{
    return fp_tube(p, f) + p->gears;
}

/* its spool has ended with its filament beyond the hub */
static inline void fp_ends(const FpPaths *p, FpFil *f)
{
    if (f->out >= 0 && !f->ended) {
        f->ended = true;
        f->tail = -p->inlet;
    }
}

/* the filament goes through the buffer in its head's tube (none: false) */
static inline bool fp_through_xbuf(const FpPaths *p, const FpFil *f)
{
    double at = fp_tube(p, f) - p->xbuf_at;

    return p->xtravel[f->path] > 0 && f->out >= 0 && f->tip > at && !(f->ended && f->tail > at);
}

/* its front end has reached the head's switch (and its tail has not passed it) */
static inline bool fp_at_head(const FpPaths *p, const FpFil *f)
{
    return f->out >= 0 && f->tip >= fp_tube(p, f) - 1e-9 && !(f->ended && f->tail >= fp_tube(p, f));
}

/* in the extruder's gears */
static inline bool fp_in_gears(const FpPaths *p, const FpFil *f)
{
    return f->out >= 0 && f->tip >= fp_gears(p, f) - 1e-9 && !(f->ended && f->tail >= fp_gears(p, f));
}

/*
 * Slack `a` mm more (less, a < 0) between the hub and the gears: the buffer in the tube takes it first
 * where the filament goes through one, then the unit's own.  What neither can take: > 0 the motor pushes
 * against full buffers (and stands), < 0 the filament is taut.
 */
static inline double fp_slack(FpPaths *p, FpFil *f, double a)
{
    double x, nb;

    if (fp_through_xbuf(p, f)) {
        /* (a filament the gears do not grip cannot stretch it: its spring keeps it at rest at least) */
        bool held = f->tip > fp_gears(p, f) + 1e-9 && !(f->ended && f->tail >= fp_gears(p, f));  /* (gripped: past them) */
        double low = held ? 0 : p->xtravel[f->path] * p->xrest;

        x = p->xslack[f->path] + a;
        if (a < 0 && x < low) {
            x = p->xslack[f->path] < low ? p->xslack[f->path] : low;
        }
        x = x < 0 ? 0 : x > p->xtravel[f->path] ? p->xtravel[f->path] : x;
        a -= x - p->xslack[f->path];
        p->xslack[f->path] = x;
    }
    nb = f->buf + a;
    f->buf = nb < 0 ? 0 : nb > p->buffer ? p->buffer : nb;
    return nb - f->buf;
}

/*
 * How far (mm past its hub) the front end of `f` may go forward before another piece of filament stops
 * it, in the same tube (its rear end) or at the joint (a piece from another tube in the common part).
 * Measured as distances before the head's switch: a piece blocks the joint while it reaches into the
 * common part from its own tube; once all of it is in the common part, only its rear end does.
 */
static inline double fp_stop(const FpPaths *p, const FpFil *f)
{
    double mine = fp_tube(p, f) - f->tip, stop = 1e9;
    int i;

    for (i = 0; i < p->nfil + FP_LOOSE; i++) {
        const FpFil *o = i < p->nfil ? p->fil[i] : &p->loose[i - p->nfil];
        double front, rear, barrier;

        if (o == f || o->out < 0 || o->path != f->path) {
            continue;
        }
        front = fp_tube(p, o) - o->tip;
        rear = o->ended ? fp_tube(p, o) - o->tail : 1e9;
        if (o->unit == f->unit) {
            barrier = front < mine ? rear : -1e9;               /* ahead of it in its own tube */
        } else {
            barrier = front >= p->joint ? -1e9 : rear >= p->joint ? p->joint : rear;
        }
        if (barrier > -1e9 && mine >= barrier - 1e-9 && fp_tube(p, f) - barrier < stop) {
            stop = fp_tube(p, f) - barrier;
        }
    }
    return stop;
}

/*
 * The filament `f` moves while the unit's motor turns it by `feed` mm (> 0 forwards; the caller has made
 * it 0 where the motor has nothing to move) and the extruder by `de` mm.  `jam`: stuck in the unit, no
 * motor moves it; `block`: its front end goes no further than this (mm past the hub; 1e9: nothing).  What
 * left the unit: what the front end advanced by plus what the buffers' slack grew by (its odometer
 * counts that).
 */
static inline double fp_move(FpPaths *p, FpFil *f, double feed, double de, bool jam, double block)
{
    double gears = fp_gears(p, f), tip = f->tip, buf = f->buf, moved, left;
    double xslack = p->xslack[f->path];
    bool xthrough = fp_through_xbuf(p, f);

    if (f->out < 0) {
        return 0;
    }
    if (f->tip > gears + 1e-9 || (f->tip >= gears - 1e-9 && de > 0)) {
        /*
         * in the gears (past them, or at them while they turn forwards): the extruder moves it, the
         * buffers take the difference.  Turning backwards they push it out only to their own place:
         * there they let go of it, and a tip that only reached the standing gears is not held.
         */
        double d = de < gears - f->tip ? gears - f->tip : de;

        if (d > 0 && f->tip + d > block) {
            d = block > f->tip ? block - f->tip : 0;    /* blocked beyond the gears: they slip */
        }
        f->tip += d;
        /* full (> 0): the motor pushes against it and stands; taut (< 0): pulled through the unit, or the motor pulls and stands */
        left = fp_slack(p, f, feed - d);
        if (left < 0 && de > 0 && jam) {
            f->tip += left;                     /* the extruder cannot pull it out of the unit: its gears slip */
        }
    } else if (feed >= 0) {
        double stop = de > 0 ? 1e9 : gears;     /* the gears take it only while they turn */
        double other = fp_stop(p, f);

        if (other < stop) {
            stop = other;
        }
        if (block < stop) {
            stop = block > f->tip ? block : f->tip;     /* blocked beyond the outlet: the buffers fill against it */
        }
        f->tip += feed;
        if (f->tip > stop) {
            left = f->tip - stop;
            f->tip = stop;
            fp_slack(p, f, left);
        }
    } else {
        /* pulled back by the motor: first the slack, then the filament */
        left = fp_slack(p, f, feed);
        if (left < 0) {
            f->tip += left;
        }
        if (f->tip <= 0) {
            f->tip = 0;
            f->out = -1;                        /* behind the hub again: in its lane */
            f->ended = false;
        }
    }
    moved = (f->tip - tip) + (f->buf - buf) + (xthrough ? p->xslack[f->path] - xslack : 0);
    if (xthrough && !fp_through_xbuf(p, f)) {
        p->xslack[f->path] = p->xtravel[f->path] * p->xrest;    /* nothing through it now: it rests */
    }
    /* what went out of the nozzle is not in the path: the front end stays there (it left the unit all the same) */
    if (f->tip > fp_tube(p, f) + p->nozzle) {
        f->tip = fp_tube(p, f) + p->nozzle;
    }
    if (f->ended) {
        f->tail += moved;
        if (f->tail >= gears) {
            f->out = -1;                        /* its end is through the gears: what is left is in the hot end */
            f->ended = false;
        }
    }
    return moved;
}

/*
 * The cutter cuts what is under it on head `path`: a front end beyond the blade is now at the blade, the
 * rest is the hot end's.  A loose piece wholly beyond it is gone.  How many filaments it cut.
 */
static inline int fp_cut(FpPaths *p, int path)
{
    int i, cut = 0;

    for (i = 0; i < p->nfil + FP_LOOSE; i++) {
        FpFil *f = i < p->nfil ? p->fil[i] : &p->loose[i - p->nfil];
        double blade = fp_tube(p, f) + p->cutter;

        if (f->out < 0 || f->path != path || f->tip <= blade) {
            continue;
        }
        cut++;
        if (f->ended && f->tail >= blade) {
            f->out = -1;
            f->ended = false;
        } else {
            f->tip = blade;
        }
    }
    return cut;
}

/*
 * With `detach`: a unit's filament whose tail is past its hub goes on as a loose piece, and the unit has
 * none beyond its hub any more.  True if it did.
 */
static inline bool fp_detach(FpPaths *p, FpFil *f)
{
    int i;

    if (!p->detach || f->out < 0 || !f->ended || f->tail < 0) {
        return false;
    }
    for (i = 0; i < FP_LOOSE; i++) {
        if (p->loose[i].out < 0) {
            p->loose[i] = *f;
            p->loose[i].tube = fp_tube(p, f);
            p->loose[i].hub = 0;
            f->out = -1;
            f->ended = false;
            f->tip = f->buf = 0;
            return true;
        }
    }
    return false;
}

/* the loose pieces move with the extruder of their head only */
static inline void fp_move_loose(FpPaths *p, const double de[FP_PATHS])
{
    int i;

    for (i = 0; i < FP_LOOSE; i++) {
        FpFil *f = &p->loose[i];

        if (f->out >= 0) {
            fp_move(p, f, 0, de[f->path], false, 1e9);
        }
    }
}

/* the buffer in head `path`'s tube: how far it is compressed (0 .. its travel), -1 none there */
static inline double fp_xbuf(const FpPaths *p, int path)
{
    if (path < 0 || path >= FP_PATHS || p->xtravel[path] <= 0) {
        return -1;
    }
    return p->xslack[path];
}

#endif  /* FILAMENT_PATH_C_INC */
