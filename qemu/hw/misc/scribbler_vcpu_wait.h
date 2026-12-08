/*
 * scribbler: the wait of an idle processor's thread until its next timer, on Windows and macOS
 * (accel/tcg/icount-common.c, icount_vcpu_sleeps_itself(); tcg-accel-ops-rr.c, rr_wait_io_event()).
 *
 * An idle controller chip's processor thread sleeps until the chip's next timer itself, rather
 * than through the main loop (three threads woken and the big lock passed twice for every timer).
 * On Linux it waits on its condition variable (halt_cond), which every kick of the processor
 * broadcasts, and the wait ends to the microsecond (pthread_cond_timedwait, timer slack 1 ns).
 * Elsewhere a condition variable's wait does not end when asked: Windows' waits whole
 * milliseconds, to a tick of the system's clock; macOS puts off the end by a share of the time
 * asked, up to 8 times it (hw/misc/scribbler_darwin.h).  So there the thread drops the big lock
 * and waits for an event that every kick sets, or for a timer that ends when asked:
 *   Windows  an auto-reset event, and a high-resolution waitable timer (Windows 10 1803 and
 *            later; the main loop's waits use the same kind: util/qemu-timer.c), both in one
 *            WaitForMultipleObjects;
 *   macOS    one kqueue: a user event (EVFILT_USER, triggered by the kick) and a timer with no
 *            leeway (EVFILT_TIMER, NOTE_CRITICAL, as scribbler_darwin.h's own sleeps);
 *   other    QEMU's own mutex and condition variable and a flag: a test of this path on Linux
 *            (built with -DSCRIBBLER_VCPU_WAIT_EVENT) - everything but the system's wait is the
 *            same as on Windows and macOS.
 * The event stays set until a wait takes it, so a kick that comes after the thread's last look
 * at its work and before it waits ends the wait at once: never lost.  A kick that comes after a
 * wait ended by its time ends the next wait at once: the thread looks again and waits again.
 * Where none can be had - no high-resolution timer, SCRIBBLER_HIRES_WAIT=0 (Windows), 'w' not
 * in SCRIBBLER_MAC_TIMING (macOS) - svw_init() is false and the thread waits as QEMU has it.
 *
 * Tried alone (kick before a wait, during it, after it; how late timed waits end):
 *   cc -DSCRIBBLER_VCPU_WAIT_TEST -x c -o /tmp/vw qemu/hw/misc/scribbler_vcpu_wait.h -lpthread && /tmp/vw
 *   x86_64-w64-mingw32-gcc -DSCRIBBLER_VCPU_WAIT_TEST -x c -o vw.exe qemu/hw/misc/scribbler_vcpu_wait.h
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_MISC_SCRIBBLER_VCPU_WAIT_H
#define HW_MISC_SCRIBBLER_VCPU_WAIT_H

#if defined(_WIN32) || defined(__APPLE__) || defined(SCRIBBLER_VCPU_WAIT_EVENT) || \
    defined(SCRIBBLER_VCPU_WAIT_TEST)
/* the idle processor's thread waits on this, not on its condition variable */
#define SCRIBBLER_VCPU_WAIT 1

#ifdef SCRIBBLER_VCPU_WAIT_TEST
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifdef _WIN32
#include <windows.h>
#else
/* QEMU's QemuMutex and QemuCond as qemu-thread-posix.c has them, for the test alone */
#include <pthread.h>
#include <time.h>
#include <errno.h>
typedef struct { pthread_mutex_t m; } QemuMutex;
typedef struct { pthread_cond_t c; } QemuCond;
static inline void qemu_mutex_init(QemuMutex *m) { pthread_mutex_init(&m->m, NULL); }
static inline void qemu_mutex_lock(QemuMutex *m) { pthread_mutex_lock(&m->m); }
static inline void qemu_mutex_unlock(QemuMutex *m) { pthread_mutex_unlock(&m->m); }
static inline void qemu_cond_init(QemuCond *c)
{
    pthread_condattr_t a;

    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&c->c, &a);
}
static inline void qemu_cond_signal(QemuCond *c) { pthread_cond_signal(&c->c); }
static inline bool qemu_cond_timedwait_ns_impl(QemuCond *c, QemuMutex *m, int64_t ns, const char *f, int l)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    ns += ts.tv_nsec;
    ts.tv_sec += ns / 1000000000;
    ts.tv_nsec = ns % 1000000000;
    return pthread_cond_timedwait(&c->c, &m->m, &ts) != ETIMEDOUT;
}
#endif
#endif /* SCRIBBLER_VCPU_WAIT_TEST */

#ifdef __APPLE__
#include "hw/misc/scribbler_darwin.h"
#define SVW_KICK_IDENT  2       /* the user event's; the timer's is 1 */
#endif
#ifdef _WIN32
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#endif

typedef struct ScribblerVcpuWait {
#ifdef _WIN32
    HANDLE event, timer;
#elif defined(__APPLE__)
    int kq;
#else
    QemuMutex lock;
    QemuCond cond;
    bool set;
#endif
} ScribblerVcpuWait;

/* once, before the first wait or kick; false: none to be had here, wait as QEMU has it */
static inline bool svw_init(ScribblerVcpuWait *w)
{
#ifdef _WIN32
    const char *off = getenv("SCRIBBLER_HIRES_WAIT");

    if (off && !strcmp(off, "0")) {
        return false;
    }
    w->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    w->event = CreateEventW(NULL, FALSE, FALSE, NULL);      /* auto-reset: a wait that takes it clears it */
    if (!w->timer || !w->event) {
        if (w->timer) {
            CloseHandle(w->timer);
        }
        if (w->event) {
            CloseHandle(w->event);
        }
        return false;
    }
    return true;
#elif defined(__APPLE__)
    struct kevent64_s ev = { .ident = SVW_KICK_IDENT, .filter = EVFILT_USER, .flags = EV_ADD | EV_CLEAR };

    w->kq = scribbler_mac('w') ? kqueue() : -1;
    if (w->kq < 0) {
        return false;
    }
    if (kevent64(w->kq, &ev, 1, NULL, 0, 0, NULL) != 0) {
        close(w->kq);
        return false;
    }
    return true;
#else
    qemu_mutex_init(&w->lock);
    qemu_cond_init(&w->cond);
    w->set = false;
    return true;
#endif
}

/* from any thread: end the wait going on, or else the next one */
static inline void svw_kick(ScribblerVcpuWait *w)
{
#ifdef _WIN32
    SetEvent(w->event);
#elif defined(__APPLE__)
    struct kevent64_s ev = { .ident = SVW_KICK_IDENT, .filter = EVFILT_USER, .fflags = NOTE_TRIGGER };

    kevent64(w->kq, &ev, 1, NULL, 0, 0, NULL);
#else
    qemu_mutex_lock(&w->lock);
    w->set = true;
    qemu_cond_signal(&w->cond);
    qemu_mutex_unlock(&w->lock);
#endif
}

/* until kicked, or ns (> 0) have passed; the caller holds no lock */
static inline void svw_wait_ns(ScribblerVcpuWait *w, int64_t ns)
{
#ifdef _WIN32
    HANDLE both[2] = { w->event, w->timer };
    LARGE_INTEGER due;
    DWORD ms = (DWORD)MIN(ns / 1000000 + 1, 1000000000LL);
    DWORD got;

    due.QuadPart = -MAX(ns / 100, 1);           /* from now, in 100 ns */
    if (!SetWaitableTimer(w->timer, &due, 0, NULL, NULL, FALSE)) {
        WaitForSingleObject(w->event, ms);      /* (whole milliseconds, as QEMU's) */
        return;
    }
    /* (the wait's own time, 100 ms more, only in case the timer never ends it) */
    got = WaitForMultipleObjects(2, both, FALSE, ms + 100);
    if (got != WAIT_OBJECT_0 + 1) {
        CancelWaitableTimer(w->timer);          /* (arming it again clears it, if it has ended since) */
    }
#elif defined(__APPLE__)
    struct kevent64_s timer = {
        .ident = 1, .filter = EVFILT_TIMER, .flags = EV_ADD | EV_ONESHOT,
        .fflags = NOTE_NSECONDS | NOTE_CRITICAL | NOTE_LEEWAY, .data = MAX(ns, 1),
    };
    struct kevent64_s got[2];
    struct timespec most = { (ns + 100000000) / 1000000000, (ns + 100000000) % 1000000000 };
    int n, i;
    bool timed_out = false;

    n = kevent64(w->kq, &timer, 1, got, 2, 0, &most);
    while (n < 0 && errno == EINTR) {
        n = kevent64(w->kq, NULL, 0, got, 2, 0, &most);
    }
    for (i = 0; i < n; i++) {
        timed_out |= got[i].filter == EVFILT_TIMER;
    }
    if (!timed_out) {
        scribbler_mac_timer_set(w->kq, 0, false);   /* kicked (or no timer): this one's end is not wanted */
    }
#else
    qemu_mutex_lock(&w->lock);
    if (!w->set) {
        qemu_cond_timedwait_ns_impl(&w->cond, &w->lock, ns, __FILE__, __LINE__);
    }
    w->set = false;
    qemu_mutex_unlock(&w->lock);
#endif
}

#ifdef SCRIBBLER_VCPU_WAIT_TEST
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static int64_t svw_now(void)
{
#ifdef _WIN32
    LARGE_INTEGER c, f;

    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (int64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
#endif
}

static ScribblerVcpuWait tw;
static volatile int64_t kick_after_ns;

#ifdef _WIN32
static DWORD WINAPI kicker(LPVOID arg)
#else
static void *kicker(void *arg)
#endif
{
    int64_t t0 = svw_now();

    while (svw_now() - t0 < kick_after_ns) {
    }
    svw_kick(&tw);
    return 0;
}

static void kick_later(int64_t ns)
{
    kick_after_ns = ns;
#ifdef _WIN32
    CloseHandle(CreateThread(NULL, 0, kicker, NULL, 0, NULL));
#else
    pthread_t t;

    pthread_create(&t, NULL, kicker, NULL);
    pthread_detach(t);
#endif
}

/* how long a wait of ns took (ns) */
static int64_t timed(int64_t ns)
{
    int64_t t0 = svw_now();

    svw_wait_ns(&tw, ns);
    return svw_now() - t0;
}

int main(void)
{
    int64_t t, late, most = 0, sum = 0;
    int i, n = 1000;

#ifdef _WIN32
    timeBeginPeriod(1);
#endif
    if (!svw_init(&tw)) {
        printf("no wait to be had here (as QEMU's then)\n");
        return 2;
    }
    t = timed(2000000);
    CHECK(t >= 1900000, "a 2 ms wait ended after %.3f ms", t / 1e6);
    printf("a 2 ms wait: %.3f ms\n", t / 1e6);

    svw_kick(&tw);
    t = timed(500000000);
    CHECK(t < 50000000, "kicked before it, a 500 ms wait took %.3f ms", t / 1e6);
    t = timed(2000000);
    CHECK(t >= 1900000, "the kick was taken once: the next 2 ms wait took %.3f ms", t / 1e6);

    kick_later(5000000);
    t = timed(500000000);
    CHECK(t >= 4000000 && t < 100000000, "kicked 5 ms into a 500 ms wait: it took %.3f ms", t / 1e6);
    printf("kicked 5 ms into a 500 ms wait: %.3f ms\n", t / 1e6);

    t = timed(1000000);
    svw_kick(&tw);              /* after a wait ended by its time: ends the next at once */
    t = timed(500000000);
    CHECK(t < 50000000, "kicked after a wait, the next 500 ms wait took %.3f ms", t / 1e6);
    t = timed(1000000);
    CHECK(t >= 900000, "... and the one after waited (%.3f ms)", t / 1e6);

    for (i = 0; i < n; i++) {
        late = timed(200000) - 200000;
        CHECK(late >= -20000, "a 0.2 ms wait ended %.3f ms early", -late / 1e6);
        sum += late;
        most = MAX(most, late);
    }
    printf("%d waits of 0.2 ms: late by %.3f ms on average, %.3f at most\n", n, sum / 1e6 / n, most / 1e6);

    for (i = 0; i < 200; i++) {         /* kicks racing the waits' ends: none lost */
        kick_later(i % 7 * 50000);
        t = timed(400000000);
        CHECK(t < 100000000, "round %d: a kick %d us in was lost (%.3f ms)", i, i % 7 * 50, t / 1e6);
    }
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
#endif /* SCRIBBLER_VCPU_WAIT_TEST */

#endif /* _WIN32, __APPLE__, SCRIBBLER_VCPU_WAIT_EVENT */

#endif
