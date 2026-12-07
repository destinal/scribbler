/*
 * scribbler: a printer's computer that computes without a break and is short of the host's CPU.
 *
 * The board's watch (system/cpu-timers.c, board_watch_thread()) slows the printer's time for a
 * busy board only while something moves or the chips find the board late: an idle printer's
 * board works in bursts of 150-300 ms and nothing is waiting for it.  That left one case out: a
 * board that computes for seconds on end with nothing moving.  On the printer that takes what
 * its processor takes.  In the emulator the printer's time is the host's clock, whatever the
 * emulated processor got done: when other work on the host leaves the board's emulator half of
 * what its processors would take, the same computing lasts twice as long in the printer's time,
 * while the chips' clocks run on.  The printer's own programs see a processor half as fast as
 * theirs, and their limits are set for theirs:
 *   - Klipper with other programs busy on the board: its clock queries go unanswered for 5 s
 *     ("Lost communication with MCU") - seen on a Snapmaker U1 with a CPU test in its Linux
 *     right after Klipper was ready (2026-12-06);
 *   - Klipper going through an accelerometer's samples after a resonance test, inside its
 *     reactor, answering nobody: Creality's master-server drops its connection to a Klipper that
 *     sends no status for 10 s and the first-start self-check stays at its input-shaping stage
 *     for good - seen on an Ender-3 V4 with the host's load at 10-24 (2026-12-05), Klipper
 *     silent for 11.1 s where the same stretch takes 6.0-6.2 s on a host with room.
 * Not among them: Klipper's service restarted with a heater on, and the chip shutting down
 * ("Missed scheduling of next digital out event") - the chip holds the old Klipper's last heater
 * command for 5 s (MAX_HEAT_TIME) and a restart that takes longer ends so on a real printer too;
 * seen after install-cfs.sh's `systemctl restart` with the hotend heating, never after
 * TURN_OFF_HEATERS first (Ender-3 V3 SE with Kalico, 2026-12-06).
 *
 * So: once the board's busiest processor has been above the watch's upper mark for
 * BOUND_WINDOWS windows in a row (a second: longer than an idle printer's bursts), and over
 * the last half second the emulator got less of the host's CPU than its processors not halted
 * would have taken running, time is slowed by what it lacked: wanted / got.  Not compounding,
 * and no more than that: at that factor the emulated processor does in a second of the
 * printer's time what it does on a host with room.  A board that computes and gets all it
 * wants is not slowed here - then the emulated processor is as fast as this host can make it.
 * A window below the lower mark ends the stretch.
 *
 * The factor is the clock file's board_bound_pct, shown as "your computer is busy" (what the
 * host withholds, not what the board computes).  Kept apart from cpu-timers.c so that it can be
 * tried alone:
 *   cc -DBOARD_BOUND_TEST -x c -o /tmp/bb qemu/hw/misc/scribbler_board_bound.h && /tmp/bb
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_MISC_SCRIBBLER_BOARD_BOUND_H
#define HW_MISC_SCRIBBLER_BOARD_BOUND_H

#define BOUND_WINDOWS       100         /* 10 ms windows: a second of computing without a break */
#define BOUND_SPAN          50          /* the host's share, reckoned over the last that many windows (half a second) */
#define BOUND_SHORT_PCT     90          /* short of the host's CPU: got less than this much of what it wanted */

/*
 * The share is a plain sum over half a second, not a running average of 10 ms windows: Windows
 * counts a process's CPU time in whole clock ticks of 15.6 ms, so a window reads 0 or 15.6 ms
 * whatever was used; an average of those swings by a tenth and would read "short" on a board
 * that got all it wanted.  Over 500 ms the tick is 3 %, inside BOUND_SHORT_PCT.
 */
typedef struct BoardBound {
    int windows;            /* windows in a row with the busiest processor above the upper mark */
    int n, at;              /* windows in the ring, the next to write */
    int got[BOUND_SPAN], wanted[BOUND_SPAN];    /* per window, per mille of a core: the host's CPU the emulator got,
                                                 * and what its processors not halted would have taken running */
    long long got_sum, wanted_sum;
} BoardBound;

/*
 * One window of the watch: the busiest processor (per mille), the emulator's CPU time and its
 * processors' not-halted time over the window (per mille of a core each), the watch's marks.
 * Returns the factor to slow by, per cent, or 0: none.
 */
static inline int board_bound_pct(BoardBound *b, int most, int got_pm, int wanted_pm, int high, int low, int max_pct)
{
    long long got;
    int pct;

    if (most < low || wanted_pm <= 0) {
        b->windows = b->n = b->at = 0;
        b->got_sum = b->wanted_sum = 0;
        return 0;
    }
    if (most > high) {
        b->windows++;
    }
    if (b->n == BOUND_SPAN) {
        b->got_sum -= b->got[b->at];
        b->wanted_sum -= b->wanted[b->at];
    } else {
        b->n++;
    }
    b->got[b->at] = got_pm;
    b->wanted[b->at] = wanted_pm;
    b->got_sum += got_pm;
    b->wanted_sum += wanted_pm;
    b->at = (b->at + 1) % BOUND_SPAN;
    if (b->windows < BOUND_WINDOWS || b->n < BOUND_SPAN || b->wanted_sum <= 0 || b->got_sum * 100 >= b->wanted_sum * BOUND_SHORT_PCT) {
        return 0;
    }
    got = b->got_sum > b->wanted_sum / 20 ? b->got_sum : b->wanted_sum / 20;      /* (at least a 20th of what it wanted) */
    pct = (int)(b->wanted_sum * 100 / (got > 0 ? got : 1));
    return pct > max_pct ? max_pct : pct;
}

/*
 * The busy board (cpu-timers.c board_watch_thread()): the next factor the board asks for, per
 * cent (0: none), from the last one and how busy its busiest processor was (per mille; smooth:
 * over about 100 ms) - 3 % a window above the upper mark (10 % with a deadline open), 1 % a
 * window below the lower.  It counts only while the chips find Klipper late (pressed: a timed
 * command came with less than 60 ms ahead, or a homing's renewal came late - printer_boards.c
 * kw_lead()); with a deadline open between chips (between) by the busiest processor's own
 * window as well.  A board whose processors compute while Klipper keeps its lead is not slowed:
 * on the printer a program busy on one core leaves Klipper its own.
 *   Until 2026-12-06 a board busy while steps were queued (moving) was slowed whether Klipper
 * was late or not: a K1C with a loop busy on one of its two cores homed in 250 s where it takes
 * 47 (the owner's choice, B, of three: 2026-12-06).  Klipper itself falling behind shows as
 * pressed, and a host that withholds CPU is answered by the floor (cpu-timers.c) and
 * board_bound_pct() above.
 */
static inline int board_busy_pct(int pct, int smooth, int busy, int most, int armed, int between, int pressed, int klipper,
                                 int high, int low, int max_pct)
{
    int b;

    if (!armed && !klipper) {
        return 0;
    }
    b = !pressed ? 0 : armed && between ? (smooth > most ? smooth : most) : armed ? (smooth > busy ? smooth : busy) : smooth;
    pct = pct > 100 ? pct : 100;
    if (b > high) {
        pct = pct + pct * (armed ? 10 : 3) / 100 + 1;
        pct = pct < max_pct ? pct : max_pct;
    } else if (b < low) {
        pct = pct - pct / 100 - 1;
        pct = pct > 100 ? pct : 100;
    }
    return pct > 100 ? pct : 0;
}

#ifdef BOARD_BOUND_TEST
#include <stdio.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    BoardBound b = { 0 };
    int i, pct = 0, first = -1, worst = 0;

    /* an idle printer's bursts: 300 ms flat out and starved, 700 ms at rest - never slowed */
    for (i = 0; i < 1000; i++) {
        pct = i % 100 < 30 ? board_bound_pct(&b, 1000, 300, 1000, 930, 800, 2000) : board_bound_pct(&b, 100, 50, 100, 930, 800, 2000);
        worst = pct > worst ? pct : worst;
    }
    CHECK(worst == 0, "bursts of 300 ms were slowed to %d", worst);
    /* computing without a break with all the host it wants: never slowed */
    b = (BoardBound){ 0 };
    for (i = 0, worst = 0; i < 2000; i++) {
        pct = board_bound_pct(&b, 1000, 990 + i % 20, 1000, 930, 800, 2000);
        worst = pct > worst ? pct : worst;
    }
    CHECK(worst == 0, "a board with room on the host was slowed to %d", worst);
    /* computing without a break on half of what it wants: after a second, by 2, and no more */
    b = (BoardBound){ 0 };
    for (i = 0, worst = 0; i < 1200; i++) {
        pct = board_bound_pct(&b, 1000, i & 1 ? 700 : 300, 1000, 930, 800, 2000);
        if (pct && first < 0) {
            first = i;
        }
        worst = pct > worst ? pct : worst;
    }
    CHECK(first == BOUND_WINDOWS - 1, "slowed from window %d, not after a second", first);
    CHECK(pct >= 190 && pct <= 210 && worst <= 215, "half the host: %d at the end, %d at most (want 200)", pct, worst);
    /* two processors busy, one of them run: 2000 wanted, 1000 got */
    b = (BoardBound){ 0 };
    for (i = 0; i < 300; i++) {
        pct = board_bound_pct(&b, 1000, 1000, 2000, 930, 800, 2000);
    }
    CHECK(pct >= 195 && pct <= 205, "two processors on one core: %d (want 200)", pct);
    /* the band between the marks neither counts nor ends the stretch; below the lower mark it is over at once */
    pct = board_bound_pct(&b, 850, 425, 850, 930, 800, 2000);
    CHECK(pct >= 195 && pct <= 205 && b.windows == 300, "in the band: %d, %d windows", pct, b.windows);
    pct = board_bound_pct(&b, 700, 350, 700, 930, 800, 2000);
    CHECK(pct == 0 && b.windows == 0, "below the lower mark: %d, %d windows", pct, b.windows);
    /* almost nothing of the host: no more than the limit */
    b = (BoardBound){ 0 };
    for (i = 0; i < 300; i++) {
        pct = board_bound_pct(&b, 1000, 10, 1000, 930, 800, 2000);
    }
    CHECK(pct == 2000, "starved outright: %d (want the limit, 2000)", pct);
    /* a little short (95 %): within what is let pass */
    b = (BoardBound){ 0 };
    for (i = 0; i < 300; i++) {
        pct = board_bound_pct(&b, 1000, 950, 1000, 930, 800, 2000);
    }
    CHECK(pct == 0, "5 %% short: %d (want 0)", pct);
    /*
     * The busy board (board_busy_pct()): a loop busy on one core while steps are queued and Klipper
     * keeps its lead - never slowed; Klipper's commands coming late - slowed, 3 % a window, to the
     * limit; on time again - back to none.  A homing (armed) late: 10 % a window.
     */
    for (i = 0, pct = 0, worst = 0; i < 3000; i++) {
        pct = board_busy_pct(pct, 1000, 1000, 1000, 0, 0, 0, 1, 930, 800, 2000);
        worst = pct > worst ? pct : worst;
    }
    CHECK(worst == 0, "busy while moving, Klipper on time: slowed to %d", worst);
    for (i = 0, pct = 0; i < 3000; i++) {
        pct = board_busy_pct(pct, 1000, 1000, 1000, 1, 0, 0, 1, 930, 800, 2000);
    }
    CHECK(pct == 0, "busy during a homing, its renewals on time: %d", pct);
    for (i = 0, pct = 0, first = -1; i < 200; i++) {
        pct = board_busy_pct(pct, 1000, 1000, 1000, 0, 0, 1, 1, 930, 800, 2000);
        if (pct >= 2000 && first < 0) {
            first = i;
        }
    }
    CHECK(first > 50 && first < 150 && pct == 2000, "busy and Klipper late: the limit after %d windows (want about 100)", first);
    for (i = 0; i < 400; i++) {
        pct = board_busy_pct(pct, 1000, 1000, 1000, 0, 0, 0, 1, 930, 800, 2000);
    }
    CHECK(pct == 0, "Klipper on time again: back to %d", pct);
    for (i = 0, pct = 0; i < 20; i++) {
        pct = board_busy_pct(pct, 1000, 1000, 1000, 1, 0, 1, 1, 930, 800, 2000);
    }
    CHECK(pct > 500, "a homing late: %d after 200 ms", pct);
    CHECK(board_busy_pct(500, 1000, 1000, 1000, 0, 0, 1, 0, 930, 800, 2000) == 0, "no Klipper and no deadline: none");
    /* Windows: the CPU time read in whole ticks of 15.6 ms (each window 0 or 1560), on average all it wanted - never slowed */
    b = (BoardBound){ 0 };
    {
        long long owed = 700;

        for (i = 0, worst = 0; i < 3000; i++) {
            int got = 0;

            owed += 950 + (int)(i * 2654435761u >> 22) % 100;     /* about 10 ms of a core used each window */
            if (owed >= 1560) {
                got = 1560;                                 /* a tick charged */
                owed -= 1560;
            }
            pct = board_bound_pct(&b, 1000, got, 1000, 930, 800, 2000);
            worst = pct > worst ? pct : worst;
        }
    }
    CHECK(worst == 0, "Windows' 15.6 ms ticks on a board with all it wants: slowed to %d", worst);
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
#endif

#endif
