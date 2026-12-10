/*
 * The BCM2835's watchdog (in its power-management block, PM), as Linux's bcm2835_wdt.c and the
 * Raspberry Pi firmware use it.  Plain C, so the stand-alone test runs it; bcm2835_powermgt.c
 * (QEMU's model, patched: see patches/qemu-11.1.3.patch) drives it with a timer.
 *
 * QEMU's model reset the machine at once when PM_RSTC was given the "full reset" setting - that
 * is, when Linux ARMED the watchdog (bcm2835_wdt_start), not when it ran out.  A Raspberry Pi OS
 * initramfs ("Disarming watchdog...") and systemd's watchdog both arm it, so the board restarted
 * in a loop.  Here:
 *   - PM_WDOG (bits 0-19) is the time left, in ticks of 1/65536 s (Linux: WDOG_TICKS_TO_SECS is
 *     ticks >> 16).  Writing it loads the counter; it counts down from then on; reading it gives
 *     what is left.
 *   - PM_RSTC's WRCFG field (bits 4-5) says what the counter's end does: 0x20 "full reset" arms
 *     it; anything else (Linux's stop writes 0x102, the reset value) disarms it.
 *   - Armed and run out: the board resets (or powers off when PM_RSTS holds the halt partition,
 *     Linux's 63, as QEMU's model had it), and PM_RSTS says so afterwards (HADWRH, bit 6), which
 *     Linux reports as the last boot's cause (WDIOF_CARDRESET).
 *   - Linux's restart (bcm2835_restart) loads 10 ticks and arms it: the board resets 153 us later.
 * Simplified: the counter's resolution is the host's clock, not 1/65536 s steps.
 *
 * Stand-alone test: cc -DSCRIBBLER_BCM2835_WDOG_TEST -x c -o /tmp/wdog scribbler_bcm2835_wdog.h && /tmp/wdog
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SCRIBBLER_BCM2835_WDOG_H
#define SCRIBBLER_BCM2835_WDOG_H

#include <stdbool.h>
#include <stdint.h>

#define WDOG_TICKS_PER_S    65536
#define WDOG_TIME_MASK      0x000fffffu
#define WDOG_WRCFG_MASK     0x00000030u
#define WDOG_WRCFG_FULL     0x00000020u
#define WDOG_RSTS_HADWRH    0x00000040u
#define WDOG_RSTS_HALT      0x00000555u     /* partition 63 in RSTS's alternate bits: power off */
#define WDOG_RSTC_RESET     0x00000102u
#define WDOG_RSTS_RESET     0x00001000u

typedef struct ScribblerWdog {
    uint32_t rstc, rsts;
    uint32_t load;          /* ticks loaded into PM_WDOG */
    int64_t loaded_at;      /* when (ns) */
    bool fired;             /* the last reset was this watchdog's */
} ScribblerWdog;

/* what the counter's end does */
enum { WDOG_NOTHING, WDOG_RESET, WDOG_POWEROFF };

static inline int64_t wdog_ticks_ns(uint64_t ticks)
{
    return (int64_t)(ticks * 1000000000ull / WDOG_TICKS_PER_S);
}

static inline bool wdog_armed(const ScribblerWdog *w)
{
    return (w->rstc & WDOG_WRCFG_MASK) == WDOG_WRCFG_FULL;
}

/* the board's reset: the registers' reset values; PM_RSTS keeps that the watchdog did it */
static inline void wdog_reset(ScribblerWdog *w)
{
    w->rstc = WDOG_RSTC_RESET;
    w->rsts = WDOG_RSTS_RESET | (w->fired ? WDOG_RSTS_HADWRH : 0);
    w->load = 0;
    w->loaded_at = 0;
    w->fired = false;
}

/* PM_WDOG as read at `now`: the ticks left */
static inline uint32_t wdog_left(const ScribblerWdog *w, int64_t now)
{
    int64_t gone = now - w->loaded_at;
    uint64_t ticks = gone <= 0 ? 0 : (uint64_t)gone * WDOG_TICKS_PER_S / 1000000000ull;

    return ticks >= w->load ? 0 : w->load - (uint32_t)ticks;
}

/* when (ns) the board is to reset, or -1: not armed */
static inline int64_t wdog_deadline(const ScribblerWdog *w)
{
    return wdog_armed(w) ? w->loaded_at + wdog_ticks_ns(w->load) : -1;
}

static inline void wdog_write_wdog(ScribblerWdog *w, uint32_t value, int64_t now)
{
    w->load = value & WDOG_TIME_MASK;
    w->loaded_at = now;
}

static inline void wdog_write_rstc(ScribblerWdog *w, uint32_t value)
{
    w->rstc = value;
}

/* the deadline has come (the caller's timer): what the board does */
static inline int wdog_expire(ScribblerWdog *w, int64_t now)
{
    int64_t d = wdog_deadline(w);

    if (d < 0 || now < d) {
        return WDOG_NOTHING;
    }
    w->fired = true;
    return (w->rsts & 0xfff) == WDOG_RSTS_HALT ? WDOG_POWEROFF : WDOG_RESET;
}

#ifdef SCRIBBLER_BCM2835_WDOG_TEST
#include <stdio.h>
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    ScribblerWdog w = { .fired = false };
    const int64_t S = 1000000000;

    wdog_reset(&w);
    CHECK(!wdog_armed(&w) && wdog_deadline(&w) < 0, "after reset: not armed");
    CHECK(w.rsts == WDOG_RSTS_RESET, "rsts %x", w.rsts);

    /* Linux bcm2835_wdt_start with 15 s: WDOG first, then RSTC full reset: armed, not reset */
    wdog_write_wdog(&w, 15u << 16, 1 * S);
    wdog_write_rstc(&w, (w.rstc & ~WDOG_WRCFG_MASK) | WDOG_WRCFG_FULL);
    CHECK(wdog_armed(&w), "armed");
    CHECK(wdog_expire(&w, 1 * S + 1000) == WDOG_NOTHING, "arming does not reset");
    CHECK(wdog_deadline(&w) == 16 * S, "deadline %lld", (long long)wdog_deadline(&w));
    CHECK(wdog_left(&w, 6 * S) == 10u << 16, "left after 5 s: %u", wdog_left(&w, 6 * S));

    /* pinged (WDOG written again) at 10 s: the deadline moves */
    wdog_write_wdog(&w, 15u << 16, 10 * S);
    CHECK(wdog_expire(&w, 16 * S) == WDOG_NOTHING && wdog_deadline(&w) == 25 * S, "ping moves the deadline");

    /* stopped (Linux writes 0x102): never resets */
    wdog_write_rstc(&w, WDOG_RSTC_RESET);
    CHECK(!wdog_armed(&w) && wdog_expire(&w, 100 * S) == WDOG_NOTHING, "disarmed");

    /* armed again and left alone: resets at its end, and RSTS tells afterwards */
    wdog_write_wdog(&w, 1u << 16, 200 * S);
    wdog_write_rstc(&w, WDOG_WRCFG_FULL);
    CHECK(wdog_expire(&w, 200 * S + S - 1) == WDOG_NOTHING, "not before the end");
    CHECK(wdog_expire(&w, 201 * S) == WDOG_RESET, "reset at the end");
    wdog_reset(&w);
    CHECK(w.rsts & WDOG_RSTS_HADWRH, "rsts says watchdog reset: %x", w.rsts);
    wdog_reset(&w);
    CHECK(!(w.rsts & WDOG_RSTS_HADWRH), "a later plain reset forgets it");
    CHECK(wdog_left(&w, 300 * S) == 0, "nothing loaded: 0 left");

    /* Linux's restart: 10 ticks, armed: resets about 153 us later */
    wdog_write_wdog(&w, 10, 400 * S);
    wdog_write_rstc(&w, WDOG_WRCFG_FULL);
    CHECK(wdog_deadline(&w) - 400 * S == 152587, "restart after %lld ns", (long long)(wdog_deadline(&w) - 400 * S));
    CHECK(wdog_expire(&w, 400 * S + 152587) == WDOG_RESET, "restart resets");

    /* power off: partition 63 in RSTS, then the restart */
    wdog_reset(&w);
    w.rsts = (w.rsts & ~0xfffu) | WDOG_RSTS_HALT;
    wdog_write_wdog(&w, 10, 500 * S);
    wdog_write_rstc(&w, WDOG_WRCFG_FULL);
    CHECK(wdog_expire(&w, 501 * S) == WDOG_POWEROFF, "halt partition: power off");

    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails != 0;
}
#endif
#endif
