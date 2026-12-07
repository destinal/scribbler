/* Host check of MIPS Cause writes taken without the BQL (QEMU patch: target/mips/internal.h mips_cause_update(),
 * hw/mips/mips_int.c, target/mips/system/cp0_timer.c).  Built and run by causerace.sh, which cuts
 * mips_cause_update() out of a patched QEMU tree (causerace-cut.inc) - the patched source's own function.
 * Thread A = a vCPU taking TLB exceptions without the lock: writes ExcCode and BD through mips_cause_update().
 * Thread B = the interrupt lines, written as mips_int.c and cp0_timer.c write them (qatomic_or/qatomic_and on
 * CP0_Cause; causerace.sh checks the tree has no other kind of write): sets and clears IP bits and checks after
 * each change that its own bits are what it last wrote.  -DBREAK=1: thread A writes Cause the old way (read,
 * change, write back): lost lines must be found. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define qatomic_read(p) __atomic_load_n(p, __ATOMIC_RELAXED)
#define qatomic_cmpxchg(p, o, n) ({ __typeof__(*(p)) _o = (o); __atomic_compare_exchange_n(p, &_o, (n), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); _o; })
#define qatomic_or(p, v) __atomic_fetch_or(p, v, __ATOMIC_SEQ_CST)
#define qatomic_and(p, v) __atomic_fetch_and(p, v, __ATOMIC_SEQ_CST)
#define CP0Ca_IP 8
#define CP0Ca_EC 2
#define CP0Ca_BD 31
typedef struct { volatile int32_t CP0_Cause; } CPUMIPSState;
#include "causerace-cut.inc"
static CPUMIPSState env;
static volatile int stop;
static long n_a, lost;
static void *thread_a(void *x)
{
    for (unsigned i = 0; !stop; i++, n_a++) {
#if BREAK == 1
        int32_t c = env.CP0_Cause;
        c = (c & ~(0x1f << CP0Ca_EC | 1u << CP0Ca_BD)) | ((i % 3 + 1) << CP0Ca_EC) | ((i & 1u) << CP0Ca_BD);
        env.CP0_Cause = c;
#else
        mips_cause_update(&env, 0x1f << CP0Ca_EC, (i % 3 + 1) << CP0Ca_EC);
        mips_cause_update(&env, 1u << CP0Ca_BD, (i & 1u) << CP0Ca_BD);
#endif
    }
    return NULL;
}
int main(int argc, char **argv)
{
    long n = argc > 1 ? atol(argv[1]) : 20000000;
    pthread_t a;
    uint32_t mine = 0;
    pthread_create(&a, NULL, thread_a, NULL);
    for (long i = 0; i < n; i++) {
        int line = i % 8;
        uint32_t bit = 1u << (line + CP0Ca_IP);
        if ((i / 8) & 1) { qatomic_or((int32_t *)&env.CP0_Cause, bit); mine |= bit; }
        else { qatomic_and((int32_t *)&env.CP0_Cause, ~bit); mine &= ~bit; }
        if (((uint32_t)env.CP0_Cause & (0xffu << CP0Ca_IP)) != mine) {
            lost++;
            env.CP0_Cause = (env.CP0_Cause & ~(0xff << CP0Ca_IP)) | mine;   /* put them back, go on counting */
        }
    }
    stop = 1;
    pthread_join(a, NULL);
    printf("causerace: %ld line changes, %ld exception writes, %ld lines lost\n", n, n_a, lost);
    return lost != 0;
}
