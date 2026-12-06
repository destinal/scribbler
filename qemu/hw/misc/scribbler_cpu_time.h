/*
 * scribbler: an emulator's own CPU time, and the share of the host's CPU its processors get.
 *
 * The board's watch (system/cpu-timers.c, board_watch_thread()) weighs, every 10 ms, the CPU
 * time the board's emulator got against what its processors not halted would have taken
 * running: the "share", by which a board short of the host is slowed while something moves or
 * a deadline is open.  That needs the process's CPU time to the millisecond.
 *   Linux and macOS count it to the nanosecond (CLOCK_PROCESS_CPUTIME_ID).  Windows does not:
 * GetProcessTimes() goes up in whole clock ticks of 15.6 ms, charged to whatever runs when the
 * tick comes, so most 10 ms windows read no CPU at all and the rest 15.6 ms.  A window that
 * read none was a share of 0, and the watch slowed time by the most there is, 20, at once:
 * every printer on Windows ran at 1/20 whenever something moved or a deadline was open
 * (reported on 0.1.17 and 0.1.18, 2026-12-06).  So on Windows:
 *   - the CPU time is the process's cycle count (QueryProcessCycleTime: counted as threads run,
 *     not at the tick) turned into nanoseconds by a rate measured once against the performance
 *     counter - this thread's own cycles while it spins 2 ms, five times, the most of them (a
 *     spin the host interrupted counts fewer cycles, never more);
 *   - where that cannot be had (the call missing, the rate not measured), GetProcessTimes() as
 *     before, and the share is reckoned over enough windows for the tick to matter little
 *     (cpu_share_add(): at least 200 ms) with the benefit of one tick, so that a board that
 *     gets all it wants never reads short.
 * Both looked up by GetProcAddress (headers of older MinGWs lack them).
 *
 * Tried alone (the share's own checks; the CPU time read on this system):
 *   cc -DSCRIBBLER_CPU_TIME_TEST -x c -o /tmp/ct qemu/hw/misc/scribbler_cpu_time.h && /tmp/ct
 *   x86_64-w64-mingw32-gcc -DSCRIBBLER_CPU_TIME_TEST -x c -o ct.exe qemu/hw/misc/scribbler_cpu_time.h
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_MISC_SCRIBBLER_CPU_TIME_H
#define HW_MISC_SCRIBBLER_CPU_TIME_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#define CPU_SHARE_RING          64              /* windows kept */
#define CPU_SHARE_COARSE_NS     200000000LL     /* with CPU time counted in ticks: the share over at least this */

/*
 * This process's CPU time, ns (all its threads); -1: not to be had.  *tick_ns: how coarsely it
 * is counted - 0 to the nanosecond, else the clock tick it goes up by.
 */
#ifdef _WIN32
typedef BOOL (WINAPI *ScribblerCycleTimeFn)(HANDLE, PULONG64);

static ScribblerCycleTimeFn scribbler_cycles_fn(const char *name)
{
    HMODULE k = GetModuleHandleA("kernel32.dll");

    return k ? (ScribblerCycleTimeFn)(void *)GetProcAddress(k, name) : NULL;
}

static double scribbler_cycles_per_ns(void)
{
    ScribblerCycleTimeFn thread = scribbler_cycles_fn("QueryThreadCycleTime");
    LARGE_INTEGER f, t0, t;
    double best = 0;
    int i;

    if (!thread || !QueryPerformanceFrequency(&f) || f.QuadPart <= 0) {
        return 0;
    }
    for (i = 0; i < 5; i++) {
        ULONG64 c0, c1;

        QueryPerformanceCounter(&t0);
        if (!thread(GetCurrentThread(), &c0)) {
            return 0;
        }
        do {
            QueryPerformanceCounter(&t);
        } while ((t.QuadPart - t0.QuadPart) * 1000 < f.QuadPart * 2);     /* 2 ms */
        if (!thread(GetCurrentThread(), &c1)) {
            return 0;
        }
        {
            double ns = (double)(t.QuadPart - t0.QuadPart) * 1e9 / (double)f.QuadPart;
            double rate = ns > 0 ? (double)(c1 - c0) / ns : 0;

            best = rate > best ? rate : best;
        }
    }
    return best > 0.01 ? best : 0;      /* (a counter of under 10 MHz: not a cycle count) */
}

static int64_t scribbler_process_cpu_ns(int64_t *tick_ns)
{
    static int tried;
    static ScribblerCycleTimeFn process;
    static double rate;
    static int64_t tick = 15625000;
    FILETIME made, ended, sys, user;

    if (!tried) {
        DWORD adjust, increment;
        BOOL off;

        tried = 1;
        if (!getenv("SCRIBBLER_CPU_CYCLES") || strcmp(getenv("SCRIBBLER_CPU_CYCLES"), "0")) {
            ULONG64 c = 0;

            process = scribbler_cycles_fn("QueryProcessCycleTime");
            rate = process ? scribbler_cycles_per_ns() : 0;
            if (process && (!process(GetCurrentProcess(), &c) || !c)) {
                rate = 0;           /* (a stand-in that counts nothing: Wine's) */
            }
        }
        if (GetSystemTimeAdjustment(&adjust, &increment, &off) && increment) {
            tick = increment * 100LL;
        }
    }
    if (process && rate > 0) {
        ULONG64 c;

        if (process(GetCurrentProcess(), &c)) {
            *tick_ns = 0;
            return (int64_t)((double)c / rate);
        }
    }
    *tick_ns = tick;
    if (!GetProcessTimes(GetCurrentProcess(), &made, &ended, &sys, &user)) {
        return -1;
    }
    return ((int64_t)sys.dwHighDateTime << 32 | sys.dwLowDateTime) * 100 + ((int64_t)user.dwHighDateTime << 32 | user.dwLowDateTime) * 100;
}
#else
static int64_t scribbler_process_cpu_ns(int64_t *tick_ns)
{
    struct timespec ts;

    *tick_ns = 0;
    return clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) ? -1 : ts.tv_sec * 1000000000LL + ts.tv_nsec;
}
#endif

/*
 * The share of the host's CPU, per mille (1000: all it wanted), window by window: the CPU time
 * the emulator got and the time its processors were not halted, ns, over the window's length.
 * With CPU time counted to the nanosecond (tick_ns 0) the share is this window's alone, as it
 * always was; counted in ticks, it is reckoned over the last windows that make up at least
 * CPU_SHARE_COARSE_NS, one tick more than was counted (the tick not yet charged).
 */
typedef struct CpuShare {
    int n, at;
    int64_t got[CPU_SHARE_RING], wanted[CPU_SHARE_RING], span[CPU_SHARE_RING];
} CpuShare;

static inline int cpu_share_add(CpuShare *s, int64_t got_ns, int64_t wanted_ns, int64_t window_ns, int64_t tick_ns,
                                int64_t *got_over, int64_t *wanted_over)
{
    int64_t got = 0, wanted = 0, span = 0;
    int i, k;

    s->got[s->at] = got_ns > 0 ? got_ns : 0;
    s->wanted[s->at] = wanted_ns > 0 ? wanted_ns : 0;
    s->span[s->at] = window_ns > 0 ? window_ns : 0;
    s->at = (s->at + 1) % CPU_SHARE_RING;
    s->n += s->n < CPU_SHARE_RING;
    for (k = 0; k < s->n; k++) {
        i = (s->at - 1 - k + 2 * CPU_SHARE_RING) % CPU_SHARE_RING;
        got += s->got[i];
        wanted += s->wanted[i];
        span += s->span[i];
        if (!tick_ns || span >= CPU_SHARE_COARSE_NS) {
            break;
        }
    }
    if (tick_ns) {
        got += tick_ns;
    }
    *got_over = got;
    *wanted_over = wanted;
    if (wanted <= 0 || got >= wanted) {
        return 1000;
    }
    return (int)(got * 1000 / wanted);
}

#ifdef SCRIBBLER_CPU_TIME_TEST
#include <stdio.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    CpuShare s;
    int64_t g, w, owed;
    int i, sh, least;

    /* counted to the nanosecond: each window on its own, as before */
    memset(&s, 0, sizeof(s));
    sh = cpu_share_add(&s, 5000000, 10000000, 10000000, 0, &g, &w);
    CHECK(sh == 500, "fine: half of a window: %d", sh);
    sh = cpu_share_add(&s, 10000000, 10000000, 10000000, 0, &g, &w);
    CHECK(sh == 1000 && g == 10000000, "fine: the next window alone: %d", sh);
    sh = cpu_share_add(&s, 0, 10000000, 10000000, 0, &g, &w);
    CHECK(sh == 0, "fine: a window with nothing: %d", sh);
    /* Windows' ticks: a board that gets all it wants (one processor busy), charged 15.6 ms a tick - never short */
    memset(&s, 0, sizeof(s));
    for (i = 0, owed = 7000000, least = 1000; i < 3000; i++) {
        int64_t got = 0;

        owed += 9500000 + (int64_t)(i * 2654435761u >> 22) % 1000000;      /* 9.5-10.5 ms of a core used */
        if (owed >= 15625000) {
            got = 15625000;
            owed -= 15625000;
        }
        sh = cpu_share_add(&s, got, 10000000, 10000000, 15625000, &g, &w);
        least = sh < least ? sh : least;
    }
    CHECK(least == 1000, "ticks: a board with all it wants read short: %d", least);
    /* ... on half of what it wants: about half, after the 200 ms */
    memset(&s, 0, sizeof(s));
    for (i = 0, owed = 0; i < 500; i++) {
        int64_t got = 0;

        owed += 5000000;
        if (owed >= 15625000) {
            got = 15625000;
            owed -= 15625000;
        }
        sh = cpu_share_add(&s, got, 10000000, 10000000, 15625000, &g, &w);
    }
    CHECK(sh >= 480 && sh <= 660 && w == 200000000, "ticks: half the host (a tick's benefit on top): %d over %lld ms", sh, (long long)(w / 1000000));
    /* ... stopped outright: low (a tick's benefit only) */
    for (i = 0; i < 30; i++) {
        sh = cpu_share_add(&s, 0, 10000000, 10000000, 15625000, &g, &w);
    }
    CHECK(sh < 100, "ticks: stopped: %d", sh);
    {
        int64_t tick, a = scribbler_process_cpu_ns(&tick), b;
        volatile double x = 0;

        for (i = 0; i < 30000000; i++) {
            x += i * 0.5;
        }
        b = scribbler_process_cpu_ns(&tick);
        printf("this system: CPU time read %s (tick %.3f ms); a busy loop: %.1f ms of CPU (%g)\n",
               tick ? "in ticks" : "finely", tick / 1e6, (b - a) / 1e6, (double)x);
        CHECK(a >= 0 && b > a, "the CPU time goes up: %lld -> %lld", (long long)a, (long long)b);
    }
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
#endif

#endif
