/*
 * tools/speedcheck/cbench.c: small benchmarks for a guest of an emulator, statically linked; run as a program
 * (cbench [scale] [name,...]) or as /init of a bare initramfs (scale and names from the kernel's command line:
 * CS_SCALE=, CS_ONLY=), where it prints and powers the machine off.  One line a test:
 *   name  units  wall S s  cpu S s  UNITS-PER-CPU-SECOND /cpu-s  UNITS-PER-WALL-SECOND /wall-s
 * What each one is for is said at it; speedcheck.py reads the lines.  Nothing here knows a printer.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <sys/mount.h>
#include <sys/wait.h>
#include <sched.h>

static double now(clockid_t c)
{
    struct timespec ts;
    clock_gettime(c, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static volatile uint32_t sink;
static volatile double fsink;

/* about 5 instructions an iteration (see the disassembly in NOTES.md) */
__attribute__((noinline)) static void t_int(long n)
{
    uint32_t x = 12345, y = 0;
    for (long i = 0; i < n; i++) {
        x = x * 1664525u + 1013904223u;
        y ^= x >> 7;
    }
    sink = y;
}

__attribute__((noinline)) static uint32_t f1(uint32_t a) { return a * 3 + 1; }
__attribute__((noinline)) static uint32_t f2(uint32_t a) { return a ^ (a >> 3); }
static uint32_t (*volatile fp[2])(uint32_t) = { f1, f2 };

/* calls through a pointer and returns: every one a jump through a register */
__attribute__((noinline)) static void t_call(long n)
{
    uint32_t x = 1;
    for (long i = 0; i < n; i++) {
        x = fp[i & 1](x);
    }
    sink = x;
}

/* direct calls of a function on another page (and its returns) */
__attribute__((noinline, section(".text.far"), aligned(4096))) uint32_t far1(uint32_t a) { return a * 5 + 3; }
__attribute__((noinline, section(".text.far2"), aligned(4096))) uint32_t far2(uint32_t a) { return a ^ (a >> 5); }
__attribute__((noinline)) static void t_far(long n)
{
    uint32_t x = 1;
    for (long i = 0; i < n; i += 2) {
        x = far1(x);
        x = far2(x);
    }
    sink = x;
}

/*
 * A large program: 1024 small functions, 512 bytes apart (128 pages of code), called through a table in an order
 * that keeps changing - what an interpreter or any big program does to an emulator's caches of translated code.
 */
#define PF(n) __attribute__((noinline, aligned(512))) static uint32_t pf##n(uint32_t a) { return a * 31 + n; }
#define PF4(n) PF(n##0) PF(n##1) PF(n##2) PF(n##3)
#define PF16(n) PF4(n##0) PF4(n##1) PF4(n##2) PF4(n##3)
#define PF64(n) PF16(n##0) PF16(n##1) PF16(n##2) PF16(n##3)
#define PF256(n) PF64(n##0) PF64(n##1) PF64(n##2) PF64(n##3)
PF256(0) PF256(1) PF256(2) PF256(3)
#define PN(n) pf##n,
#define PN4(n) PN(n##0) PN(n##1) PN(n##2) PN(n##3)
#define PN16(n) PN4(n##0) PN4(n##1) PN4(n##2) PN4(n##3)
#define PN64(n) PN16(n##0) PN16(n##1) PN16(n##2) PN16(n##3)
#define PN256(n) PN64(n##0) PN64(n##1) PN64(n##2) PN64(n##3)
static uint32_t (*const ptab[1024])(uint32_t) = { PN256(0) PN256(1) PN256(2) PN256(3) };

__attribute__((noinline)) static void t_prog(long n)
{
    uint32_t x = 1, r = 12345;
    for (long i = 0; i < n; i++) {
        r = r * 1664525u + 1013904223u;
        x = ptab[(r >> 12) & 1023](x);
    }
    sink = x;
}

__attribute__((noinline)) static void t_float(long n)
{
    double x = 0.5, y = 0;
    for (long i = 0; i < n; i++) {
        x = x * 1.0000001 + 0.25;
        y += x / (i + 1.5);
    }
    fsink = y;
}

static uint8_t *bufa, *bufb;
#define MB (1 << 20)

__attribute__((noinline)) static void t_copy(long n)       /* MiB copied, 1 MiB at a time */
{
    for (long i = 0; i < n; i++) {
        memcpy(bufb, bufa, MB);
        bufa[i & 0xfff]++;
    }
    sink = bufb[7];
}

/* loads spread over 32 MiB: one page each, more pages than any address cache holds */
__attribute__((noinline)) static void t_spread(long n)
{
    uint32_t x = 1, s = 0;
    for (long i = 0; i < n; i++) {
        x = x * 1664525u + 1013904223u;
        s += bufa[(x >> 7) & (32 * MB - 1)];
    }
    sink = s;
}

/* loads and stores within 64 KiB */
__attribute__((noinline)) static void t_mem(long n)
{
    uint32_t x = 1, s = 0;
    uint32_t *p = (uint32_t *)bufa;
    for (long i = 0; i < n; i++) {
        x = x * 1664525u + 1013904223u;
        p[(x >> 9) & 0x3fff] += i;
        s += p[(x >> 5) & 0x3fff];
    }
    sink = s;
}

__attribute__((noinline)) static void t_sys(long n)
{
    for (long i = 0; i < n; i++) {
        syscall(SYS_getppid);
    }
}

__attribute__((noinline)) static void t_fault(long n)      /* pages touched for the first time */
{
    while (n > 0) {
        long k = n > 4096 ? 4096 : n;
        uint8_t *p = mmap(NULL, k * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            return;
        }
        for (long i = 0; i < k; i++) {
            p[i * 4096] = 1;
        }
        munmap(p, k * 4096);
        n -= k;
    }
}

/* round trips between two processes on one processor, a byte each way through pipes: two changes of process each */
static int pp_fp;
__attribute__((noinline)) static void t_pp(long n)
{
    int a[2], b[2];
    char c = 'x';
    volatile double x = 1.5;
    cpu_set_t set;

    CPU_ZERO(&set);
    CPU_SET(0, &set);
    sched_setaffinity(0, sizeof(set), &set);
    if (pipe(a) || pipe(b)) {
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        while (read(a[0], &c, 1) == 1 && c != 'q') {
            if (pp_fp) {
                x = x * 1.0000001 + 0.25;
            }
            if (write(b[1], &c, 1) != 1) {
                break;
            }
        }
        _exit(0);
    }
    for (long i = 0; i < n; i++) {
        if (pp_fp) {
            x = x * 1.0000001 + 0.25;
        }
        if (write(a[1], &c, 1) != 1 || read(b[0], &c, 1) != 1) {
            break;
        }
    }
    c = 'q';
    if (write(a[1], &c, 1) == 1) {
        waitpid(pid, NULL, 0);
    }
    close(a[0]); close(a[1]); close(b[0]); close(b[1]);
    CPU_ZERO(&set);
    for (int i = 0; i < 8; i++) {
        CPU_SET(i, &set);
    }
    sched_setaffinity(0, sizeof(set), &set);
    fsink = x;
}

__attribute__((noinline)) static void t_ppf(long n)       /* the same, both using floating point every time */
{
    pp_fp = 1;
    t_pp(n);
    pp_fp = 0;
}

static const char *only;

static void run(const char *name, long units, void (*fn)(long))
{
    if (only && !strstr(only, name)) {
        return;
    }
    if (only && strstr(only, name)[strlen(name)] != ',' && strstr(only, name)[strlen(name)] != 0) {
        return;
    }
    double w = now(CLOCK_MONOTONIC), c = now(CLOCK_PROCESS_CPUTIME_ID);
    fn(units);
    w = now(CLOCK_MONOTONIC) - w;
    c = now(CLOCK_PROCESS_CPUTIME_ID) - c;
    printf("%-8s %10ld units  wall %7.3f s  cpu %7.3f s  %13.0f /cpu-s  %13.0f /wall-s\n", name, units, w, c,
           units / (c > 1e-6 ? c : 1e-6), units / (w > 1e-6 ? w : 1e-6));
    fflush(stdout);
}

int main(int argc, char **argv)
{
    double scale = argc > 1 ? atof(argv[1]) : 1.0;
    int init = getpid() == 1;

    only = argc > 2 ? argv[2] : NULL;
    if (init) {
        mount("proc", "/proc", "proc", 0, NULL);
        const char *s = getenv("CS_SCALE");
        if (s) {
            scale = atof(s);
        }
        if (getenv("CS_ONLY")) {
            only = getenv("CS_ONLY");
        }
        printf("cs-cbench as init, scale %g\n", scale);
    }
    bufa = mmap(NULL, 32 * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    bufb = mmap(NULL, MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (bufa == MAP_FAILED || bufb == MAP_FAILED) {
        printf("no memory\n");
        return 1;
    }
    memset(bufa, 1, 32 * MB);
    memset(bufb, 1, MB);
    for (int pass = 0; pass < (init ? 2 : 1); pass++) {
        run("int", (long)(20000000 * scale), t_int);
        run("call", (long)(10000000 * scale), t_call);
        run("far", (long)(10000000 * scale), t_far);
        run("prog", (long)(10000000 * scale), t_prog);
        run("float", (long)(10000000 * scale), t_float);
        run("mem", (long)(10000000 * scale), t_mem);
        run("spread", (long)(5000000 * scale), t_spread);
        run("copy", (long)(200 * scale), t_copy);
        run("sys", (long)(500000 * scale), t_sys);
        run("fault", (long)(50000 * scale), t_fault);
        run("pp", (long)(20000 * scale), t_pp);
        run("ppf", (long)(20000 * scale), t_ppf);
    }
    if (init) {
        FILE *f = fopen("/proc/cpuinfo", "r");
        char line[256];
        while (f && fgets(line, sizeof(line), f)) {
            if (strstr(line, "BogoMIPS") || strstr(line, "model name") || strstr(line, "Features")) {
                fputs(line, stdout);
            }
        }
        fflush(stdout);
        sync();
        reboot(RB_POWER_OFF);
    }
    return 0;
}
