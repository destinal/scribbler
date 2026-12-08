/*
 * tools/speedcheck/selfmod.c - a program that replaces its own code and tells when an emulator (or a processor)
 * runs the old code.
 *
 * A translating emulator keeps translated blocks and several short cuts to them (a per-processor jump cache, direct
 * links between blocks, look-ups compiled into the blocks).  Every one of them must be dropped when the guest changes
 * what is at an address.  This program changes it in every way a Linux process can, calls the code in every way a
 * program does, and each generated function returns generation << 8 | function number: a stale run names the
 * function, how many generations old the code was, the way it was replaced and the way it was called.
 *
 * Replacing ("how"):  inplace   written over, the pages readable, writable and executable throughout
 *                     mprotect  made writable, written, made executable again
 *                     unmap     munmap, then mmap at the same address (another page of memory, or the same again)
 *                     mapover   mmap MAP_FIXED over the live mapping
 *                     thread    written in place by a second thread (on another processor when there is one)
 *                     thrmap    mapped over by that second thread
 *                     fork      a child maps over and checks its own; the parent must still have the old
 * Calling ("call"):   ptr       through a function pointer from this program's own text
 *                     far       through a jump instruction on a page that is never replaced (a direct jump to
 *                               another page)
 *                     near      through a jump instruction in the replaced page itself
 *                     ret       a replaced function that calls out and is returned into
 *
 * usage: selfmod [-n ITERATIONS] [-s SECONDS] [-v how,how...] [-k call,call...] [-c CPU|hop|free] [-a 0|1|2]
 *                [-w UPTIME] [-T] [-q]
 *   -n  rounds over the chosen ways (default 200)      -s  run for so many seconds instead
 *   -c  stay on one processor, hop to the next one every generation ("hop", the default), or leave it to the kernel
 *   -a  0: nothing else mapped near the code (Linux then frees the page table with it and invalidates the whole
 *       megabyte); 1: a neighbour page stays mapped (only the code's own pages are invalidated); 2: both in turn
 *       (default)
 *   -w  wait until the system has been up so many seconds      -T  ARM: generate Thumb code      -q  only the result
 * Exit status 0: nothing stale; 1: stale code was run; 2: the test could not run.  Last line:
 *   "selfmod: N calls checked, M stale".
 * Static, no files written.  Builds for ARM (A32; Thumb code generated with -T), AArch64, MIPS32 little endian and x86-64
 * (the last to try the test itself on the computer it runs on).  Run as /init of a bare initramfs it powers off after;
 * its options then come from the kernel's command line after "--".  speedcheck.py runs it.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sched.h>
#include <pthread.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/reboot.h>
#include <sys/mount.h>

#define CODE_AT   ((uint8_t *)0x50000000)
#define CODE_LEN  8192
#define NFN       16                            /* 512 bytes apart: eight on each page */
#define SLOT      (CODE_LEN / NFN)
#define FIXED_AT  ((uint8_t *)0x50400000)       /* never replaced; in another megabyte, so it is no "neighbour" */
#define FIXED_LEN 4096
#define ANCHOR_AT (CODE_AT + 0x20000)

typedef uint32_t (*fn_t)(void);
enum { H_INPLACE, H_MPROTECT, H_UNMAP, H_MAPOVER, H_THREAD, H_THRMAP, H_FORK, N_HOW };
enum { K_PTR, K_FAR, K_NEAR, K_RET, N_CALL };
static const char *how_name[N_HOW] = { "inplace", "mprotect", "unmap", "mapover", "thread", "thrmap", "fork" };
static const char *call_name[N_CALL] = { "ptr", "far", "near", "ret" };

static int thumb, quiet, ncpu = 1;
static unsigned long checked, stale;

static void put32(uint8_t *at, uint32_t v) { memcpy(at, &v, 4); }
static void put16(uint8_t *at, uint16_t v) { memcpy(at, &v, 2); }

#if defined(__arm__)
static uint8_t *t2_mov(uint8_t *at, int top, uint32_t imm16)       /* movw / movt r0, #imm16 */
{
    put16(at, (top ? 0xf2c0 : 0xf240) | ((imm16 >> 11) & 1) << 10 | (imm16 >> 12));
    put16(at + 2, ((imm16 >> 8) & 7) << 12 | (imm16 & 0xff));
    return at + 4;
}
static uint8_t *t2_branch(uint8_t *at, int link, uint8_t *to)       /* b.w / bl */
{
    int32_t off = to - (at + 4);
    uint32_t s = (off >> 24) & 1, i1 = (off >> 23) & 1, i2 = (off >> 22) & 1;
    put16(at, 0xf000 | s << 10 | ((off >> 12) & 0x3ff));
    put16(at + 2, (link ? 0xd000 : 0x9000) | (!(i1 ^ s)) << 13 | (!(i2 ^ s)) << 11 | ((off >> 1) & 0x7ff));
    return at + 4;
}
static uint8_t *a_branch(uint8_t *at, int link, uint8_t *to)
{
    put32(at, (link ? 0xeb000000u : 0xea000000u) | (((to - (at + 8)) >> 2) & 0xffffff));
    return at + 4;
}
#endif

/* a function that returns v */
static uint8_t *put_ret_v(uint8_t *at, uint32_t v)
{
#if defined(__arm__)
    if (thumb) {
        at = t2_mov(at, 0, v & 0xffff);
        at = t2_mov(at, 1, v >> 16);
        put16(at, 0x4770);                                              /* bx lr */
        return at + 2;
    }
    put32(at, 0xe3000000u | ((v >> 12) & 0xf) << 16 | (v & 0xfff));     /* movw r0, #lo */
    put32(at + 4, 0xe3400000u | ((v >> 28) & 0xf) << 16 | ((v >> 16) & 0xfff));   /* movt r0, #hi */
    put32(at + 8, 0xe12fff1eu);                                         /* bx lr */
    return at + 12;
#elif defined(__mips__)
    put32(at, 0x3c020000u | (v >> 16));                                 /* lui v0, hi */
    put32(at + 4, 0x34420000u | (v & 0xffff));                          /* ori v0, v0, lo */
    put32(at + 8, 0x03e00008u);                                         /* jr ra */
    put32(at + 12, 0);
    return at + 16;
#elif defined(__aarch64__)
    put32(at, 0x52800000u | (v & 0xffff) << 5);                         /* movz w0, #lo */
    put32(at + 4, 0x72a00000u | (v >> 16) << 5);                        /* movk w0, #hi, lsl 16 */
    put32(at + 8, 0xd65f03c0u);                                         /* ret */
    return at + 12;
#elif defined(__x86_64__)
    at[0] = 0xb8; put32(at + 1, v); at[5] = 0xc3;                       /* mov eax, v ; ret */
    return at + 6;
#else
#error "no code generator for this processor"
#endif
}

/* a jump to another function */
static void put_jump(uint8_t *at, uint8_t *to)
{
#if defined(__arm__)
    if (thumb) {
        t2_branch(at, 0, to);
    } else {
        a_branch(at, 0, to);
    }
#elif defined(__mips__)
    put32(at, 0x08000000u | (((uintptr_t)to >> 2) & 0x3ffffff));        /* j to ; nop */
    put32(at + 4, 0);
#elif defined(__aarch64__)
    put32(at, 0x14000000u | (((to - at) >> 2) & 0x3ffffff));            /* b to */
#elif defined(__x86_64__)
    at[0] = 0xe9; put32(at + 1, (uint32_t)(to - (at + 5)));
#endif
}

/* a function that calls helper (on the page that stays) and, returned into, returns v */
static void put_call_then_v(uint8_t *at, uint8_t *helper, uint32_t v)
{
#if defined(__arm__)
    if (thumb) {
        put16(at, 0xb500);                                              /* push {lr} */
        at = t2_branch(at + 2, 1, helper);
        at = t2_mov(at, 0, v & 0xffff);
        at = t2_mov(at, 1, v >> 16);
        put16(at, 0xbd00);                                              /* pop {pc} */
    } else {
        put32(at, 0xe52de004u);                                         /* push {lr} */
        a_branch(at + 4, 1, helper);
        put32(at + 8, 0xe3000000u | ((v >> 12) & 0xf) << 16 | (v & 0xfff));
        put32(at + 12, 0xe3400000u | ((v >> 28) & 0xf) << 16 | ((v >> 16) & 0xfff));
        put32(at + 16, 0xe49df004u);                                    /* pop {pc} */
    }
#elif defined(__mips__)
    put32(at, 0x27bdfff8u);                                             /* addiu sp, sp, -8 */
    put32(at + 4, 0xafbf0004u);                                         /* sw ra, 4(sp) */
    put32(at + 8, 0x0c000000u | (((uintptr_t)helper >> 2) & 0x3ffffff));    /* jal helper */
    put32(at + 12, 0);
    put32(at + 16, 0x8fbf0004u);                                        /* lw ra, 4(sp) */
    put32(at + 20, 0x3c020000u | (v >> 16));
    put32(at + 24, 0x34420000u | (v & 0xffff));
    put32(at + 28, 0x03e00008u);                                        /* jr ra */
    put32(at + 32, 0x27bd0008u);                                        /* addiu sp, sp, 8 */
#elif defined(__aarch64__)
    put32(at, 0xa9bf7bfdu);                                             /* stp x29, x30, [sp, #-16]! */
    put32(at + 4, 0x94000000u | (((helper - (at + 4)) >> 2) & 0x3ffffff));  /* bl helper */
    put32(at + 8, 0x52800000u | (v & 0xffff) << 5);                     /* movz w0, #lo */
    put32(at + 12, 0x72a00000u | (v >> 16) << 5);                       /* movk w0, #hi, lsl 16 */
    put32(at + 16, 0xa8c17bfdu);                                        /* ldp x29, x30, [sp], #16 */
    put32(at + 20, 0xd65f03c0u);                                        /* ret */
#elif defined(__x86_64__)
    at[0] = 0xe8; put32(at + 1, (uint32_t)(helper - (at + 5)));         /* call helper */
    at[5] = 0xb8; put32(at + 6, v); at[10] = 0xc3;
#endif
}

static void put_return(uint8_t *at)
{
#if defined(__arm__)
    if (thumb) {
        put16(at, 0x4770);
    } else {
        put32(at, 0xe12fff1eu);
    }
#elif defined(__mips__)
    put32(at, 0x03e00008u);
    put32(at + 4, 0);
#elif defined(__aarch64__)
    put32(at, 0xd65f03c0u);
#elif defined(__x86_64__)
    at[0] = 0xc3;
#endif
}

static uint32_t value(uint32_t gen, int i) { return gen << 8 | i; }
static fn_t callable(uint8_t *at) { return (fn_t)(uintptr_t)((uintptr_t)at | (thumb ? 1 : 0)); }

/* slot i of the code area: +0 the function, +64 a jump to it, +128 the one that is returned into */
static void fill(uint32_t gen)
{
    for (int i = 0; i < NFN; i++) {
        uint8_t *s = CODE_AT + i * SLOT;
        put_ret_v(s, value(gen, i));
        put_jump(s + 64, s);
        put_call_then_v(s + 128, FIXED_AT + 0x800, value(gen, i));
    }
    __builtin___clear_cache((char *)CODE_AT, (char *)CODE_AT + CODE_LEN);
}

static void map_code(void)
{
    if (mmap(CODE_AT, CODE_LEN, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0)
        == MAP_FAILED) {
        printf("selfmod: no memory at the fixed address\n");
        exit(2);
    }
}

static void map_fixed(void)
{
    if (mmap(FIXED_AT, FIXED_LEN, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0)
        == MAP_FAILED) {
        printf("selfmod: no memory at the fixed address\n");
        exit(2);
    }
    for (int i = 0; i < NFN; i++) {
        put_jump(FIXED_AT + i * 64, CODE_AT + i * SLOT);
    }
    put_return(FIXED_AT + 0x800);
    __builtin___clear_cache((char *)FIXED_AT, (char *)FIXED_AT + FIXED_LEN);
}

static void set_anchor(int on)
{
    if (on) {
        volatile uint8_t *a = mmap(ANCHOR_AT, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (a != MAP_FAILED) {
            a[0] = 1;
        }
    } else {
        munmap(ANCHOR_AT, 4096);
    }
}

static double uptime(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static volatile fn_t fnp;
static unsigned calls = 0xf;

static int check(uint32_t gen, int how, int anchor, long iter, const char *who)
{
    int bad = 0;

    for (int i = 0; i < NFN; i++) {
        for (int k = 0; k < N_CALL; k++) {
            uint8_t *s = CODE_AT + i * SLOT;
            uint32_t got;

            if (!(calls >> k & 1)) {
                continue;
            }
            fnp = callable(k == K_PTR ? s : k == K_FAR ? FIXED_AT + i * 64 : k == K_NEAR ? s + 64 : s + 128);
            got = fnp();
            checked++;
            if (got != value(gen, i)) {
                bad++;
                if (bad <= 4) {
                    printf("STALE how=%s call=%s fn=%d: ran generation %u, should be %u (%d old; function %u)  "
                           "iteration %ld anchor=%d cpu=%d %s pid=%d up=%.1fs\n", how_name[how], call_name[k], i,
                           got >> 8, gen, (int)(gen - (got >> 8)), got & 0xff, iter, anchor, sched_getcpu(), who,
                           getpid(), uptime());
                    fflush(stdout);
                }
            }
        }
    }
    return bad;
}

/* the second thread: does what it is asked, one request at a time */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int req, req_how;
static uint32_t req_gen;

static void *second(void *arg)
{
    cpu_set_t set;

    if (ncpu > 1) {
        CPU_ZERO(&set);
        CPU_SET(ncpu - 1, &set);
        sched_setaffinity(0, sizeof(set), &set);
    }
    pthread_mutex_lock(&mu);
    for (;;) {
        while (!req) {
            pthread_cond_wait(&cv, &mu);
        }
        if (req_how == H_THRMAP) {
            map_code();
        }
        fill(req_gen);
        req = 0;
        pthread_cond_broadcast(&cv);
    }
    return arg;
}

static void by_thread(int how, uint32_t gen)
{
    pthread_mutex_lock(&mu);
    req_how = how;
    req_gen = gen;
    req = 1;
    pthread_cond_broadcast(&cv);
    while (req) {
        pthread_cond_wait(&cv, &mu);
    }
    pthread_mutex_unlock(&mu);
}

static void go_to_cpu(int cpu)
{
    cpu_set_t set;

    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof(set), &set);
}

static unsigned list(const char *arg, const char **names, int n)
{
    unsigned m = 0;

    for (int i = 0; i < n; i++) {
        const char *at = strstr(arg, names[i]);
        size_t l = strlen(names[i]);
        if (at && (at == arg || at[-1] == ',') && (at[l] == 0 || at[l] == ',')) {
            m |= 1u << i;
        }
    }
    if (!m) {
        printf("selfmod: nothing known in \"%s\"\n", arg);
        exit(2);
    }
    return m;
}

int main(int argc, char **argv)
{
    int init = getpid() == 1, anchors = 2, cpu = -2, st;
    long iters = 200, iter;
    double seconds = 0, wait_up = 0, t0;
    unsigned hows = (1u << N_HOW) - 1;
    uint32_t gen = 1;
    pthread_t th;

    if (init) {
        mount("proc", "/proc", "proc", 0, NULL);
    }
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(a, "-T")) { thumb = 1; continue; }
        if (!strcmp(a, "-q")) { quiet = 1; continue; }
        i++;
        if (!strcmp(a, "-n")) iters = atol(v);
        else if (!strcmp(a, "-s")) seconds = atof(v);
        else if (!strcmp(a, "-w")) wait_up = atof(v);
        else if (!strcmp(a, "-a")) anchors = atoi(v);
        else if (!strcmp(a, "-v")) hows = list(v, how_name, N_HOW);
        else if (!strcmp(a, "-k")) calls = list(v, call_name, N_CALL);
        else if (!strcmp(a, "-c")) cpu = !strcmp(v, "hop") ? -2 : !strcmp(v, "free") ? -1 : atoi(v);
        else { printf("selfmod: unknown option %s (the usage is at the top of selfmod.c)\n", a); return 2; }
    }
#if !defined(__arm__)
    thumb = 0;
#endif
    setvbuf(stdout, NULL, _IOLBF, 0);
    ncpu = sysconf(_SC_NPROCESSORS_ONLN) > 1 ? sysconf(_SC_NPROCESSORS_ONLN) : 1;
    while (uptime() < wait_up) {
        usleep(200000);
    }
    map_fixed();
    map_code();
    fill(gen);
    if (cpu >= 0) {
        go_to_cpu(cpu);
    }
    if (pthread_create(&th, NULL, second, NULL)) {
        hows &= ~(1u << H_THREAD | 1u << H_THRMAP);
    }
    t0 = uptime();
    if (!quiet) {
        printf("selfmod: %d processor(s), %s, up %.0f s, %s\n", ncpu, thumb ? "Thumb code" : "native code", t0,
               cpu == -2 ? "hopping between processors" : cpu == -1 ? "not pinned" : "pinned");
    }
    for (iter = 0; seconds > 0 ? uptime() - t0 < seconds : iter < iters; iter++) {
        for (int an = 0; an < 2; an++) {
            if (anchors != 2 && an != anchors) {
                continue;
            }
            set_anchor(an);
            for (int how = 0; how < N_HOW; how++) {
                if (!(hows >> how & 1)) {
                    continue;
                }
                if (cpu == -2 && ncpu > 1) {
                    go_to_cpu(gen % ncpu);
                }
                check(gen, how, an, iter, "before");        /* the old code is in every cache now */
                gen++;
                switch (how) {
                case H_INPLACE:
                    fill(gen);
                    break;
                case H_MPROTECT:
                    mprotect(CODE_AT, CODE_LEN, PROT_READ | PROT_WRITE);
                    fill(gen);
                    mprotect(CODE_AT, CODE_LEN, PROT_READ | PROT_EXEC);
                    break;
                case H_UNMAP:
                    munmap(CODE_AT, CODE_LEN);
                    map_code();
                    fill(gen);
                    break;
                case H_MAPOVER:
                    map_code();
                    fill(gen);
                    break;
                case H_THREAD:
                case H_THRMAP:
                    by_thread(how, gen);
                    break;
                case H_FORK: {
                    pid_t pid = fork();
                    if (pid == 0) {
                        map_code();
                        fill(gen);
                        _exit(check(gen, how, an, iter, "child") ? 1 : 0);
                    }
                    if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st)) {
                        printf("selfmod: fork failed\n");
                        return 2;
                    }
                    stale += WEXITSTATUS(st);
                    gen--;                                  /* the parent's own is the old one still */
                    stale += check(gen, how, an, iter, "parent");
                    gen++;
                    fill(gen);
                    break;
                }
                }
                stale += check(gen, how, an, iter, "after");
                if (how == H_MPROTECT) {
                    mprotect(CODE_AT, CODE_LEN, PROT_READ | PROT_WRITE | PROT_EXEC);
                }
            }
        }
    }
    printf("selfmod: %lu calls checked, %lu stale\n", checked, stale);
    fflush(stdout);
    if (init) {
        sync();
        reboot(RB_POWER_OFF);
    }
    return stale ? 1 : 0;
}
