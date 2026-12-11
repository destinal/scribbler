/*
 * Tool holders as things in the way, and a hand on the carriage.  Included by printer_boards.c
 * (before give_bounds()); the geometry at the top is plain C and has a stand-alone test:
 *     cc -DHOLDERS_TEST -x c -o t holders.c.inc -lm && ./t
 *
 * ---- the Creator 5's holders ----
 * Where a holder IS is the description's docks.heads[].x/y (the machine file's
 * mechanics.changer.docks[].at: hardware); where the firmware believes it is is its own
 * ([creator5_toolchanger] tN_dock_x/y, its saved calibration).  The firmware drives the carriage
 * to its belief; what happens there is decided here, by where the holder is:
 *   - a head hanging in its holder is a block HOLDER_BODY_MM either side of the holder's Y: the
 *     empty carriage's face meets it at the holder's X and goes no further (with belts that give,
 *     axis_step_give() stretches them, then the motor loses steps: the firmware's figure too far
 *     out);
 *   - the head's grab switch closes as the face touches it - within HOLDER_TOUCH_MM of the
 *     holder's X (the firmware's figure too short: it does not close);
 *   - the lock takes the head only within HOLDER_ALIGN_MM of the holder's Y (off by more, the
 *     carriage is against the head, the lock turns, and the head stays in its holder);
 *   - a head on the carriage goes into its own holder only within HOLDER_ALIGN_MM of its Y -
 *     off by more it strikes the holder's guides HOLDER_GUIDE_MM before its seat - and is seated
 *     (its holder switch closes) within HOLDER_TOUCH_MM of the holder's X; it cannot come near
 *     another head hanging in its holder: HOLDER_DEPTH_MM is how far a head reaches past the
 *     carriage's face;
 *   - beside a head (the carriage past its X between two holders) the carriage cannot move into
 *     it sideways.
 * NOT from a real printer: all five figures (guesses from the heads' size, about 44 mm wide at
 * 50 mm apart, and OpenCreator's approach_x 250: "inboard of approach_x nothing sits between the
 * head and the dock").
 *
 * ---- the Snapmaker U1's docks ----
 * Its X and Y motors are steppers on drivers with no belt to give: a dock in the way refuses the
 * step (lost, as against the frame).  The docks are a row along the back: past DOCK_FRONT_MM
 * before a dock's depth (the docked heads' fronts; Snapmaker's calibration point is 12 mm before
 * the dock) the carriage goes only into a dock's opening - in line with it within DOCK_ALIGN_MM
 * (empty: the dock's X; with its own head: the X it latched at) - no deeper than the dock, and at
 * the dock's depth along its sideways (latching) travel.  With a head on it, only into that
 * head's dock, or one whose head was taken away.
 *   The printer cleans a nozzle in front of that head's own, then empty, dock.  From its own
 * configuration (firmware 2.1.2.159): MOVE_TO_DISCARD_FILAMENT_POSITION goes to the far end of the
 * latching travel (horizontal_move_x, 10 mm from the dock's X) at Y 300.5, and
 * INNER_ROUGHLY_CLEAN_NOZZLE_BASE_DISCARD strokes from there over the 5 mm towards the dock's X, up
 * to Y 325.5: 6.7 mm before the depth of 332.2, the same for all four heads.  So there, and with
 * that head on, the carriage may be DOCK_CLEAN_MM wide (DOCK_ALIGN_MM to spare) and up to
 * DOCK_CLEAN_DEPTH_MM before the depth.  Further in only in line, as before: off the line it
 * strikes the dock there and never reaches the depth where a head latches.  (Until 2026-12-10 it
 * struck the fronts' line in the first stroke, lost 5 mm and missed its dock: no new U1 got through
 * its calibration.)  An estimate: the 0.7 mm the depth has to spare over the strokes; where a real
 * dock begins to touch a head off its line is not known.
 *
 * ---- the hand (control hand=...) ----
 * A person pushing the carriage, as the Creator 5's holder calibration asks ("Move the master
 * carriage by hand to T1": OpenCreator's EXTRUDER_POSITION_CALIBRATE, the motors switched off).
 * The emulator of the chip that turns X and Y moves the carriage at up to HAND_MM_S, through the
 * same limits as the motors (the frame, the holders - a hand stops against a head, it does not
 * stretch the belt), and turns the motors' rotors with the belts.  Only while the X and Y motors
 * are not driven: an emulated mainboard's coils switched off for HAND_FREE_NS (its firmware
 * switches the channels off: gd32h737.c), a simulated one's enable "pin" off; a hand still on the
 * carriage when a motor comes on lets go - it cannot hold against the motors.  Coming on, a motor
 * pulls its rotor to where its field stands: up to two full steps (the emulated mainboard's own
 * rotor model does it; the simulated one, a perfect motor, moves to the nearest place in step
 * with the firmware's count, hand_snap()).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifdef HOLDERS_TEST
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#define NPLACE  4
#define MIN(a, b)   ((a) < (b) ? (a) : (b))
#define MAX(a, b)   ((a) > (b) ? (a) : (b))
#endif

#define HOLDER_BODY_MM      20.0    /* a head in its holder: half its width (Y) */
#define HOLDER_TOUCH_MM     0.3     /* the grab switch, the holder switch: closed this close */
#define HOLDER_ALIGN_MM     1.0     /* the lock takes a head, a head goes into its holder: within this of its Y */
#define HOLDER_GUIDE_MM     3.0     /* a head on the carriage off its holder's line strikes the guides this far out */
#define HOLDER_DEPTH_MM     40.0    /* how far a head on the carriage reaches past its face (X) */
#define DOCK_FRONT_MM       12.0    /* the U1: the docked heads' fronts, before the docks' depth */
#define DOCK_CLEAN_MM       5.0     /* ... its nozzle cleaning before a head's own empty dock: how wide, from the latching travel's far end */
#define DOCK_CLEAN_DEPTH_MM 6.0     /* ... and how near the dock's depth (the strokes end 6.7 before it) */

/* the holders as they are now */
typedef struct Holders {
    int n;
    double x[NPLACE], y[NPLACE];
    uint32_t present;               /* heads hanging in their holders, a bit each */
    int carried;                    /* the head on the carriage; -1: none */
} Holders;

/* x is at most `at`: and beside it (past it already) y stays out of [y0, y1] */
static void holders_wall(double x, double y, double at, double y0, double y1, double lo[2], double hi[2])
{
    if (y > y0 && y < y1) {
        hi[0] = MIN(hi[0], at);
    } else if (x > at + 1e-6) {
        if (y <= y0) {
            hi[1] = MIN(hi[1], y0);
        } else {
            lo[1] = MAX(lo[1], y1);
        }
    }
}

/* how far the carriage at (x, y) can go in X and Y (narrows lo[], hi[]) */
static void holders_limits(const Holders *h, double x, double y, double lo[2], double hi[2])
{
    int i;

    for (i = 0; i < h->n; i++) {
        double hx = h->x[i], hy = h->y[i];
        bool there = h->present >> i & 1;

        if (h->carried < 0) {
            if (there) {
                holders_wall(x, y, hx, hy - HOLDER_BODY_MM, hy + HOLDER_BODY_MM, lo, hi);
            }
        } else if (i == h->carried) {
            if (fabs(y - hy) <= HOLDER_ALIGN_MM) {
                hi[0] = MIN(hi[0], hx);         /* into its holder, to its seat */
                if (x > hx - HOLDER_GUIDE_MM) {
                    lo[1] = MAX(lo[1], hy - HOLDER_ALIGN_MM);       /* between the guides */
                    hi[1] = MIN(hi[1], hy + HOLDER_ALIGN_MM);
                }
            } else {
                holders_wall(x, y, hx - HOLDER_GUIDE_MM, hy - HOLDER_BODY_MM, hy + HOLDER_BODY_MM, lo, hi);
            }
        } else if (there) {
            holders_wall(x, y, hx - HOLDER_DEPTH_MM, hy - 2 * HOLDER_BODY_MM, hy + 2 * HOLDER_BODY_MM, lo, hi);
        }
    }
}

/* where the carriage at (x, y) is against the holders: the one it is seated in, well enough aligned for
   the lock (-1: none), and the head whose grab switch its face presses (empty carriage; -1: none) */
static void holders_contact(const Holders *h, double x, double y, int *in, int *touch)
{
    int i;

    *in = *touch = -1;
    for (i = 0; i < h->n; i++) {
        if (x < h->x[i] - HOLDER_TOUCH_MM) {
            continue;
        }
        if (fabs(y - h->y[i]) <= HOLDER_ALIGN_MM) {
            *in = i;
        }
        if (h->carried < 0 && (h->present >> i & 1) && fabs(y - h->y[i]) < HOLDER_BODY_MM) {
            *touch = i;
        }
    }
}

/* the U1's docks as they are now */
typedef struct Docks {
    int n;
    double x[NPLACE], y[NPLACE], latch[NPLACE], retract[NPLACE];
    uint32_t out;                   /* heads taken away, a bit each */
    int carried;                    /* the head on the carriage; -1: none */
    double align, seat;             /* DOCK_ALIGN_MM, DOCK_SEAT_MM */
} Docks;

/* may the carriage be at (x, y)? */
static bool docks_allow(const Docks *k, double x, double y)
{
    double front = 1e9;
    int i;

    for (i = 0; i < k->n; i++) {
        front = MIN(front, k->y[i] - DOCK_FRONT_MM);
    }
    if (y <= front + 1e-6) {
        return true;
    }
    for (i = 0; i < k->n; i++) {
        double entry = k->carried == i ? k->x[i] + k->latch[i] - copysign(k->retract[i], k->latch[i]) : k->x[i];
        double x0 = MIN(k->x[i], k->x[i] + k->latch[i]) - k->align, x1 = MAX(k->x[i], k->x[i] + k->latch[i]) + k->align;

        if (y > k->y[i] + 1e-6 || (k->carried >= 0 && k->carried != i && !(k->out >> i & 1))) {
            continue;                           /* deeper than the dock; another head in it */
        }
        if (y >= k->y[i] - k->seat ? x >= x0 && x <= x1 : fabs(x - entry) <= k->align) {
            return true;
        }
        if (k->carried == i && y <= k->y[i] - DOCK_CLEAN_DEPTH_MM + 1e-6) {
            /* not "far"/"near": Windows headers define those as empty macros */
            double x_end = k->x[i] + k->latch[i], x_in = x_end - copysign(DOCK_CLEAN_MM, k->latch[i]);

            if (x >= MIN(x_end, x_in) - k->align && x <= MAX(x_end, x_in) + k->align) {
                return true;                    /* its nozzle cleaned in front of its own dock */
            }
        }
    }
    return false;
}

#ifdef HOLDERS_TEST
/* ---- the stand-alone test of the geometry ---- */
#include <assert.h>
#include <stdio.h>

static Holders t_c5(int carried)
{
    Holders h = { 4, { 298.219, 298.605, 298.2, 298.238 }, { 56.472, 107.1, 156.92, 207.14 }, 0xf, carried };

    if (carried >= 0) {
        h.present &= ~(1u << carried);
    }
    return h;
}

static void t_limits(const Holders *h, double x, double y, double lo[2], double hi[2])
{
    lo[0] = -2;
    hi[0] = 310;
    lo[1] = -5;
    hi[1] = 260;
    holders_limits(h, x, y, lo, hi);
}

int main(void)
{
    Holders h = t_c5(-1);
    double lo[2], hi[2];
    int in, touch;

    /* the empty carriage at T1's holder: stopped at the holder's X; between two holders it passes */
    t_limits(&h, 290, 107.1, lo, hi);
    assert(hi[0] == 298.605 && lo[1] == -5 && hi[1] == 260);
    t_limits(&h, 290, 107.1 + 19.9, lo, hi);
    assert(hi[0] == 298.605);
    t_limits(&h, 290, 132, lo, hi);
    assert(hi[0] == 310);
    /* ... past the heads' X between two holders, it cannot move sideways into either */
    t_limits(&h, 305, 132, lo, hi);
    assert(hi[0] == 310 && lo[1] == 107.1 + 20 && hi[1] == 156.92 - 20);
    /* the grab switch closes within 0.3 mm; the lock's window is 1 mm of Y */
    holders_contact(&h, 298.605 - 0.31, 107.1, &in, &touch);
    assert(in == -1 && touch == -1);
    holders_contact(&h, 298.605 - 0.29, 107.1, &in, &touch);
    assert(in == 1 && touch == 1);
    holders_contact(&h, 298.605, 107.1 + 1.5, &in, &touch);
    assert(in == -1 && touch == 1);
    /* T1 on the carriage: into its own holder on its line; off it, the guides; near another head, far before */
    h = t_c5(1);
    t_limits(&h, 290, 107.1 + 0.5, lo, hi);
    assert(hi[0] == 298.605);
    t_limits(&h, 297, 107.1 + 0.5, lo, hi);
    assert(lo[1] == 106.1 && hi[1] == 108.1);
    t_limits(&h, 290, 107.1 + 1.5, lo, hi);
    assert(hi[0] == 298.605 - HOLDER_GUIDE_MM);
    t_limits(&h, 250, 80, lo, hi);
    assert(fabs(hi[0] - (298.219 - HOLDER_DEPTH_MM)) < 1e-9);
    holders_contact(&h, 298.605 - 0.2, 107.1, &in, &touch);
    assert(in == 1 && touch == -1);

    /* the U1's docks: the opening in line, the depth, the sideways travel; elsewhere the heads' fronts */
    {
        Docks k = { 4, { 35, 102.7, 170.2, 237.7 }, { 332.2, 332.2, 332.2, 332.2 }, { 10, -10, -10, -10 }, { 1.5, 1.5, 1.5, 1.5 },
                    0, -1, 1.0, 0.5 };

        assert(docks_allow(&k, 100, 320.2) && !docks_allow(&k, 100, 320.3));
        assert(docks_allow(&k, 102.7 + 0.9, 331) && !docks_allow(&k, 102.7 + 1.1, 331));
        assert(docks_allow(&k, 102.7, 332.2) && !docks_allow(&k, 102.7, 332.3));
        assert(docks_allow(&k, 102.7 - 9, 332) && !docks_allow(&k, 102.7 - 9, 331));
        k.carried = 1;                          /* latched at 92.7, it comes out 1.5 back: 94.2 */
        assert(docks_allow(&k, 94.2, 325) && !docks_allow(&k, 102.7, 325) && !docks_allow(&k, 35, 325));
        k.out = 1;
        assert(docks_allow(&k, 35, 325));
    }
    /*
     * The U1 cleans a nozzle in front of that head's own dock: the strokes of its macro
     * (INNER_ROUGHLY_CLEAN_NOZZLE_BASE_DISCARD, mirrored for heads 1 to 3) from the x_end end of the
     * latching travel, the machine's place up to 0.3 mm off Klipper's
     */
    {
        static const double stroke[][2] = { { 0, 10 }, { -1, 15 }, { -4, -10 }, { 5, -5 }, { -5, 10 }, { 1, 5 }, { 4, -15 }, { -1, 15 },
                                            { -2, -15 }, { -2, 15 }, { 5, -15 }, { -1, 15 }, { 0, -15 }, { -1, 15 }, { 0, -15 }, { -1, 15 },
                                            { 0, -15 }, { -1, 15 }, { -1, -8 }, { 5, -7 }, { 0, -10 } };
        Docks k = { 4, { 35, 102.7, 170.2, 237.7 }, { 332.2, 332.2, 332.2, 332.2 }, { 10, -10, -10, -10 }, { 1.5, 1.5, 1.5, 1.5 },
                    0, -1, 1.0, 0.5 };
        int h, i, j, e;

        for (h = 0; h < 4; h++) {
            double side = k.latch[h] > 0 ? 1 : -1, x_end = k.x[h] + k.latch[h], line = x_end - side * k.retract[h], deepest = 0, off, y;

            for (e = -1; e <= 1; e++) {
                double x = x_end + 0.3 * e, at = 300.5 + 0.3 * e;

                k.carried = h;
                for (i = 0; i < (int)(sizeof(stroke) / sizeof(stroke[0])); i++) {
                    for (j = 1; j <= 50; j++) {
                        assert(docks_allow(&k, x + side * stroke[i][0] * j / 50, at + stroke[i][1] * j / 50));
                    }
                    x += side * stroke[i][0];
                    at += stroke[i][1];
                    deepest = at > deepest ? at : deepest;
                }
                assert(fabs(x - x_end - 0.3 * e) < 1e-9 && fabs(at - 300.5 - 0.3 * e) < 1e-9);
            }
            assert(fabs(deepest - 325.8) < 1e-9);
            /* off its line by more than 1 mm it goes no deeper than the cleaning does, and never to where a head latches */
            for (off = -12; off <= 12; off += 0.25) {
                for (y = 300; docks_allow(&k, line + off, y + 0.01) && y < 340; y += 0.01) {
                }
                assert(fabs(off) <= 1 ? fabs(y - 332.2) < 0.02 : y <= 332.2 - DOCK_CLEAN_DEPTH_MM + 0.02);
            }
            /* 5 mm off (as a carriage that lost steps): stopped 6 mm short; on the dock's other half at the heads' fronts */
            assert(!docks_allow(&k, line - side * 3, 326.3) && !docks_allow(&k, line - side * 5, 320.3) && !docks_allow(&k, k.x[h], 320.3));
            /* the same place before every other dock, its head in it: the heads' fronts, as before */
            for (i = 0; i < 4; i++) {
                if (i != h) {
                    double there = k.x[i] + k.latch[i] - (k.latch[i] > 0 ? 2.5 : -2.5);

                    assert(docks_allow(&k, there, 320.2) && !docks_allow(&k, there, 320.3) && !docks_allow(&k, there, 325.5));
                }
            }
            /* the empty carriage before that dock, its head in it: no cleaning there */
            k.carried = -1;
            assert(!docks_allow(&k, x_end - side * 2.5, 320.3));
        }
    }
    printf("holders: all passed\n");
    return 0;
}
#else
/* ---- on the printer ---- */

#define HAND_MM_S           150.0                   /* the hand's speed, at most */
#define HAND_TICK_NS        SCALE_MS                /* how often the hand moves the carriage */
#define HAND_IDLE_NS        (10 * SCALE_MS)         /* ... and the motors are looked at without one */
#define HAND_FREE_NS        (20 * SCALE_MS)         /* an emulated mainboard's motor: coils off this long - free */
#define HAND_BACK_MM        15.0                    /* hand=holderN: the carriage is brought to the holder's line this far out */
#define HAND_NEAR_MM        0.01                    /* there: as near as the motors' microsteps put it */

enum { HAND_OFF, HAND_TO, HAND_HOLDER };
enum { HAND_MOVING = 1, HAND_THERE, HAND_STOPPED };     /* World.hand_state */
enum { HAND_LET_GO_MOTORS = 1, HAND_LET_GO_ASKED };    /* World.hand_let_go: why the last hand let go */

static void axis_give_place(BoardState *s);
static void axis_move(BoardState *s, int axis, bool up);
static void give_bounds(BoardState *s, const double at[2], double lo[2], double hi[2]);

/* the Creator 5's holders as they are now */
static Holders holders_now(BoardState *s)
{
    const typeof(s->d->dock) *k = &s->d->dock;
    Holders h = { .n = k->n, .carried = s->w->tool_on - 1 };
    int i;

    for (i = 0; i < k->n; i++) {
        h.x[i] = k->x[i];
        h.y[i] = k->y[i];
        if (i != h.carried && !(s->w->head_out >> i & 1)) {
            h.present |= 1u << i;
        }
    }
    return h;
}

/* give_bounds(): the holders in the way (the Creator 5's) */
static void holders_bounds(BoardState *s, double x, double y, double lo[2], double hi[2])
{
    if (c5_docks(s->d)) {
        Holders h = holders_now(s);

        holders_limits(&h, x, y, lo, hi);
    }
}

/* axis_move(): may the carriage be where the motors have just put it?  (the U1's docks; without belts that give) */
static bool docks_let(BoardState *s)
{
    const typeof(s->d->dock) *k = &s->d->dock;
    Docks o = { .n = k->n, .out = s->w->head_out, .carried = s->w->tool_on - 1, .align = DOCK_ALIGN_MM, .seat = DOCK_SEAT_MM };
    int i;

    if (!k->n || c5_docks(s->d)) {
        return true;
    }
    for (i = 0; i < k->n; i++) {
        o.x[i] = k->x[i];
        o.y[i] = k->y[i];
        o.latch[i] = k->latch[i];
        o.retract[i] = k->retract[i];
    }
    return docks_allow(&o, coordinate(s, AXIS_X), coordinate(s, AXIS_Y));
}

/* X's and Y's motors as the mainboard drives them: which of its motors each is (-1: not one it drives itself) */
static int hand_motor(BoardState *s, int axis)
{
    const Axis *a = &s->axis[axis];

    return a->motor_r > 0 && pin_here(s, a->step_pin) ? (a->step_pin & 0xff) % 16 / 4 : -1;
}

/* is that motor free to be turned by hand? */
static bool hand_free(BoardState *s, int axis, int64_t now)
{
    int m = hand_motor(s, axis);

    if (m < 0) {
        return false;
    }
    return s->sim_fw ? !s->hand.enabled[m] : now - s->hand.driven_ns[m] >= HAND_FREE_NS;
}

/* board_motor_sense(): the emulated mainboard drives that motor's coils just now */
static void hand_driven(BoardState *s, int motor, bool driven)
{
    if (driven) {
        s->hand.driven_ns[motor] = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    }
}

/*
 * A perfect motor (the simulated mainboard) coming on after a hand turned it: its field stands where the
 * firmware's count has it, four full steps an electrical turn; the rotor goes to the nearest place there.
 */
static void hand_snap(BoardState *s, int axis, int m)
{
    const Axis *a = &s->axis[axis];
    int64_t turn = 4 * (int64_t)MAX(1, a->motor_microsteps), off = s->hand.moved[m] % turn, k;

    if (off > turn / 2) {
        off -= turn;
    } else if (off < -turn / 2) {
        off += turn;
    }
    s->hand.moved[m] = 0;
    if (off) {
        fprintf(stderr, "hand: motor %s came on %+" PRId64 " microsteps from its field: pulled into step\n",
                axis == AXIS_X ? "X" : "Y", -off);
    }
    for (k = 0; k < llabs(off); k++) {
        axis_move(s, axis, off < 0);
    }
}

/* board_pin_out(): the simulated mainboard's enable "pin" of a motor (port J, two after its step pin; low: on) */
static void hand_enable_pin(BoardState *s, int pin, int level)
{
    int axis;

    for (axis = AXIS_X; axis <= AXIS_Y; axis++) {
        int m = hand_motor(s, axis);

        if (m >= 0 && s->sim_fw && level >= 0 && pin == s->axis[axis].step_pin + 2) {
            bool on = level == 0;

            if (on && !s->hand.enabled[m]) {
                s->hand.enabled[m] = true;
                hand_snap(s, axis, m);
            }
            s->hand.enabled[m] = on;
        }
    }
}

/* the carriage put at (x, y) by hand: the motors' counts, and their rotors turned with the belts */
static void hand_place(BoardState *s, double x, double y)
{
    Axis *a = s->axis;
    int64_t want[2];
    int axis;

    if (!s->asked_known) {
        s->asked[0] = s->w->pos[AXIS_X];
        s->asked[1] = s->w->pos[AXIS_Y];
        s->asked_known = true;
    }
    want[0] = llrint((s->d->corexy ? x + y : x) * a[AXIS_X].steps_per_mm);
    want[1] = llrint((s->d->corexy ? x - y : y) * a[AXIS_Y].steps_per_mm);
    for (axis = AXIS_X; axis <= AXIS_Y; axis++) {
        int m = hand_motor(s, axis);
        int64_t d = want[axis] - s->asked[axis];

        if (m >= 0 && d) {
            /* (the rotor turns forward for a step up unless the direction is the other way round: rotor_steps()) */
            double turn = 2 * M_PI * d / (4.0 * MAX(1, a[axis].motor_microsteps));

            s->motor[m].angle = remainder(s->motor[m].angle + (a[axis].dir_low_is_up ? -turn : turn), 2 * M_PI);
            s->motor[m].speed = 0;
            s->motor[m].turned = 0;
            s->hand.moved[m] += d;
        }
        s->asked[axis] = want[axis];
        s->refused[axis] = 0;
        s->axis_blocked[axis] = false;
    }
    axis_give_place(s);                         /* (and the end switches) */
    docks_update(s);
}

/* the hand's move this tick: toward (tx, ty), at most `step`; false when something stopped it short */
static bool hand_toward(BoardState *s, double tx, double ty, double step, bool *there)
{
    double x = coordinate(s, AXIS_X), y = coordinate(s, AXIS_Y), dx = tx - x, dy = ty - y, d = hypot(dx, dy);
    double at[2], lo[2], hi[2], held[2];
    int i;

    *there = d <= HAND_NEAR_MM;
    if (*there) {
        return true;
    }
    if (d > step) {
        dx *= step / d;
        dy *= step / d;
    }
    at[0] = x + dx;
    at[1] = y + dy;
    give_bounds(s, at, lo, hi);
    for (i = 0; i < 2; i++) {
        held[i] = MAX(lo[i], MIN(hi[i], at[i]));
    }
    if (fabs(held[0] - x) > 1e-6 || fabs(held[1] - y) > 1e-6) {
        hand_place(s, held[0], held[1]);
    }
    *there = d <= step && fabs(held[0] - at[0]) < 1e-6 && fabs(held[1] - at[1]) < 1e-6;
    return fabs(held[0] - at[0]) < 1e-6 && fabs(held[1] - at[1]) < 1e-6;
}

static void hand_tick(void *opaque)
{
    BoardState *s = opaque;
    World *w = s->w;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int32_t loose = (hand_free(s, AXIS_X, now) ? 1 : 0) | (hand_free(s, AXIS_Y, now) ? 2 : 0);
    double step = HAND_MM_S * HAND_TICK_NS / 1e9;
    bool there = false, clear = true;

    if (w->motors_free != loose) {
        qatomic_set(&w->motors_free, loose);
    }
    if (w->hand != HAND_OFF && loose != 3) {
        fprintf(stderr, "hand: let go - the X and Y motors came on\n");
        qatomic_set(&w->hand_let_go, HAND_LET_GO_MOTORS);
        qatomic_set(&w->hand, HAND_OFF);
        qatomic_set(&w->hand_state, 0);
    }
    if (w->hand == HAND_TO && w->hand_state == HAND_MOVING) {
        clear = hand_toward(s, w->hand_to[0], w->hand_to[1], step, &there);
        if (there || !clear) {
            qatomic_set(&w->hand_state, there ? HAND_THERE : HAND_STOPPED);
        }
    } else if (w->hand == HAND_HOLDER && w->hand_state == HAND_MOVING) {
        /* out to the holder's line, along it, then in until it stops */
        int i = w->hand_holder;
        double hx = s->d->dock.x[i], hy = s->d->dock.y[i], x = coordinate(s, AXIS_X), y = coordinate(s, AXIS_Y);

        if (fabs(y - hy) > HAND_NEAR_MM && x > hx - HAND_BACK_MM + HAND_NEAR_MM) {
            clear = hand_toward(s, hx - HAND_BACK_MM, y, step, &there);
        } else if (fabs(y - hy) > HAND_NEAR_MM) {
            clear = hand_toward(s, x, hy, step, &there);
        } else {
            clear = hand_toward(s, hx + HAND_BACK_MM, hy, step, &there);
            if (!clear) {
                fprintf(stderr, "hand: the carriage is against holder %d at X %.3f Y %.3f\n", i, coordinate(s, AXIS_X), coordinate(s, AXIS_Y));
                qatomic_set(&w->hand_state, HAND_THERE);
                clear = true;
            }
        }
        if (!clear) {
            fprintf(stderr, "hand: stopped at X %.3f Y %.3f on the way to holder %d\n", coordinate(s, AXIS_X), coordinate(s, AXIS_Y), i);
            qatomic_set(&w->hand_state, HAND_STOPPED);
        }
    }
    timer_mod(s->hand.timer, now + (w->hand != HAND_OFF && w->hand_state == HAND_MOVING ? HAND_TICK_NS : HAND_IDLE_NS));
}

/* the emulator of the chip that turns X and Y watches its motors and moves the carriage for a hand */
static void hand_init(BoardState *s)
{
    if (!c5_docks(s->d) || hand_motor(s, AXIS_X) < 0 || hand_motor(s, AXIS_Y) < 0) {
        return;
    }
    s->hand.timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hand_tick, s);
    timer_mod(s->hand.timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + HAND_IDLE_NS);
}

/* control hand=X/Y | holderN | dockN | off */
static bool hand_control(BoardState *s, const char *v, Error **errp)
{
    const BoardDesc *d = s->d;
    World *w = s->w;
    double x, y;
    int n;

    if (!strcmp(v, "off")) {
        if (w->hand != HAND_OFF) {
            qatomic_set(&w->hand_let_go, HAND_LET_GO_ASKED);
        }
        qatomic_set(&w->hand, HAND_OFF);
        qatomic_set(&w->hand_state, 0);
        return true;
    }
    if (!c5_docks(d)) {
        error_setg(errp, "control: hand=: pushing the carriage by hand is only simulated on the Creator 5 for now");
        return false;
    }
    if (w->motors_free != 3) {
        error_setg(errp, "control: hand=%s: the X and Y motors are on, so the carriage can't be pushed (the firmware turns them off with M18 or for its holder calibration)", v);
        return false;
    }
    if ((sscanf(v, "holder%d", &n) == 1 || sscanf(v, "dock%d", &n) == 1) && n >= 0 && n < d->dock.n) {
        qatomic_set(&w->hand_holder, n);
        qatomic_set(&w->hand, HAND_HOLDER);
    } else if (sscanf(v, "%lf/%lf", &x, &y) == 2) {
        w->hand_to[0] = x;
        w->hand_to[1] = y;
        qatomic_set(&w->hand, HAND_TO);
    } else {
        error_setg(errp, "control: use hand=X/Y (mm), hand=holderN (0 to %d: into that holder until it stops) or hand=off, not \"%s\"",
                   d->dock.n - 1, v);
        return false;
    }
    qatomic_set(&w->hand_let_go, 0);
    qatomic_set(&w->hand_state, HAND_MOVING);
    return true;
}

/* the status: the hand, the motors, each head's switches and where each holder is */
static void hand_status(BoardState *s, GString *o)
{
    const BoardDesc *d = s->d;
    World *w = s->w;
    static const char *const state[] = { "", "moving", "there", "stopped" };
    static const char *const why[] = { "", "the motors came on", "asked" };
    int i;

    if (!c5_docks(d)) {
        return;
    }
    g_string_append_printf(o, ", \"hand\": {\"holding\": %s, \"state\": \"%s\", \"let_go\": \"%s\"",
                           w->hand != HAND_OFF ? "true" : "false", state[MIN(MAX(w->hand_state, 0), 3)],
                           why[MIN(MAX(w->hand_let_go, 0), 2)]);
    if (w->hand == HAND_HOLDER) {
        g_string_append_printf(o, ", \"holder\": %d", w->hand_holder);
    } else if (w->hand == HAND_TO) {
        g_string_append_printf(o, ", \"to\": [%g, %g]", w->hand_to[0], w->hand_to[1]);
    }
    g_string_append_printf(o, "}, \"motors_free\": [%s, %s], \"holders\": [", w->motors_free & 1 ? "true" : "false",
                           w->motors_free & 2 ? "true" : "false");
    for (i = 0; i < d->dock.n; i++) {
        bool out = w->head_out >> i & 1, on = w->tool_on == i + 1, at = w->dock_in == i + 1;

        g_string_append_printf(o, "%s{\"x\": %g, \"y\": %g, \"holder\": %s, \"grab\": %s}", i ? ", " : "", d->dock.x[i], d->dock.y[i],
                               !out && (!on || at) ? "true" : "false",
                               !out && (on || (w->tool_on == 0 && w->dock_touch == i + 1)) ? "true" : "false");
    }
    g_string_append(o, "]");
}
#endif
