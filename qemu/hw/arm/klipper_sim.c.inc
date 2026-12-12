/*
 * A simulated controller chip: Klipper's microcontroller protocol spoken by a model of our
 * own, in place of the chip's firmware running in an emulated processor.
 *
 * The engine below knows nothing of the emulator: it is given the bytes that come down the
 * chip's serial line and the chip's clock, and through KsHw it sends bytes back, sets and
 * reads pins, reads the converter, talks to what hangs on the chip's buses, and asks to be
 * woken.  printer_boards.c gives it the simulated printer (klipper_sim_board.c.inc); the test
 * at the end of this file gives it a made-up one:
 *     cc -DKLIPPER_SIM_TEST -x c -o t klipper_sim.c.inc -lm && ./t
 *
 * Written from Klipper's protocol documentation (docs/Protocol.md, docs/MCU_Commands.md) and
 * from what the emulated chips say on their lines; no code of Klipper's is in here.
 * Creality's additions (their fan check, their nozzle-pressure probe) are modelled from what
 * their firmware does on the line.
 *
 * The dictionary - commands, their numbers and arguments, the constants - is the firmware's
 * own, given as its JSON text: a command is modelled when its name and its arguments are the
 * ones a registered handler knows.  A command that is not stops the chip with an error that
 * says so.  The handlers come in families, a file each (klipper_sim_families.c.inc lists
 * them; docs/simulated-chip-families.md says how one is added); this file holds the engine
 * and the commands that are timed to the clock.
 *
 * Time.  Everything the firmware would do at a clock - a step, an output's edge, a look at a
 * switch, a reading - is a timer in one heap ordered by clock.  ksim_run(now) runs all that
 * are due, each at its own clock, in order: a late call moves nothing.  Clocks are 64 bits
 * here and 32 on the line.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#if defined(KLIPPER_SIM_TEST) || defined(KLIPPER_SIM_REPLAY)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <math.h>
#endif

#define KS_ARGS         20
#define KS_IDS          512             /* message numbers on the line, -256 to 255 (the stand-alone test's made-up dictionary has every family's) */
#define KS_ID(id)       ((id) + KS_IDS / 2)
#define KS_OIDS         128
#define KS_BLOCK_MAX    64
#define KS_NAME         48
#define KS_JSON_TEXT    384             /* a key or value of the dictionary at most (a format of the OpenAMS family is 280 long) */

typedef struct KSim KSim;
typedef struct KsObj KsObj;              /* (also below: the families' hooks take one) */

typedef struct KsHw {
    void *opaque;
    void (*send)(void *o, const uint8_t *buf, int len);        /* bytes to the printer's computer */
    void (*wake_at)(void *o, uint64_t clock);                  /* call ksim_run() when the chip's clock is there; UINT64_MAX: nothing waits */
    void (*pin_out)(void *o, int pin, int level);              /* drive a pin */
    void (*pin_input)(void *o, int pin, int pull);             /* make it an input; pull 1 up, 0 none */
    int (*pin_in)(void *o, int pin);                           /* its level */
    unsigned (*adc)(void *o, int pin);                         /* a reading, 0 to ADC_MAX */
    /* a datagram to the stepper driver on these pins; the answer's 8 bytes if it is a read that is answered (returns 8), else 0 */
    int (*tmc)(void *o, int tx_pin, int rx_pin, const uint8_t *msg, int len, uint8_t answer[8]);
    /* bytes to the device selected by cs_pin (-1: none) on an SPI bus; what comes back; false: nothing there (reads as 0xff) */
    bool (*spi)(void *o, int cs_pin, const uint8_t *out, uint8_t *in, int len);
    /* an HX711 on these pins: true and its conversion if one is ready (it then starts the next) */
    bool (*gauge)(void *o, int clk_pin, int data_pin, int32_t *value);
    void (*leds)(void *o, int pin, const uint8_t *data, int len);  /* a light strip's bytes, as sent */
    void (*restart)(void *o);                                  /* the chip resets itself: ksim_restart() soon */
    void (*say)(void *o, const char *text);                    /* for the chip's log */
    /* the Creator 5's chips' (klipper_sim_c5.c.inc); NULL where a board has none of it */
    double (*count_hz)(void *o, int pin);                      /* how fast what a timer counts on this pin swings (Hz); 0: nothing */
    /* a datagram to the stepper drivers on the chip's driver serial port `bus`; the answer's 8 bytes if a read is answered (returns 8) */
    int (*tmc_bus)(void *o, int bus, const uint8_t *msg, int len, uint8_t answer[8]);
    void (*pwm)(void *o, int pin, uint32_t cycle_ticks, uint32_t value, uint32_t value_max);   /* a timer's PWM on the pin */
    bool (*peek)(void *o, uint32_t addr, int size, uint32_t *value);   /* the chip's memory, as a program reads it */
    int (*canbus_id)(void *o, uint8_t uuid[6]);                /* a chip on CAN: its canbus_uuid, and its node id (-1: none); NULL: not on CAN */
    /* an I2C transfer to `address` on the bus of these pins: `out` written, then `inlen` bytes read; false: not acknowledged (klipper_sim_ldc1612.c.inc) */
    bool (*i2c)(void *o, int sda_pin, int scl_pin, int address, const uint8_t *out, int outlen, uint8_t *in, int inlen);
    /* the chip resets itself into its boot loader, which then has the line (a family's command); NULL: no such loader, a plain reset */
    void (*restart_loader)(void *o);
    /* a frame to what hangs on the chip's second serial port (the K2's extruder drive; klipper_sim_transparent.c.inc): its answer's
     * bytes, at most inmax (0: no answer); NULL: nothing there */
    int (*behind)(void *o, const uint8_t *out, int outlen, uint8_t *in, int inmax);
    /* a motor the chip drives itself (the K3's mainboard; klipper_sim_k3.c.inc), by its step pin: whether its axis is held by
     * the frame at its last step, so that its rotor stands; the current it is run at, A.  NULL: no such motors */
    bool (*motor_blocked)(void *o, int step_pin);
    void (*motor_amps)(void *o, int step_pin, double amps);
} KsHw;

typedef struct KsTimer KsTimer;
struct KsTimer {
    uint64_t t;
    void (*fn)(KSim *k, KsTimer *tm);
    void *obj;
    int at;                             /* place in the heap + 1; 0: not waiting */
};

typedef void KsHandler(KSim *k, const int64_t *a, const uint8_t *data, int dlen);

typedef struct KsCmdSlot {
    KsHandler *fn;                      /* NULL: no model */
    uint8_t known, nargs, flags;        /* known: the dictionary has this number */
    char type[KS_ARGS];                 /* 'v' or 's' */
    int8_t to[KS_ARGS];                 /* each argument's place in the handler's list */
    char name[KS_NAME];
    const struct KsStub *stub;          /* a command answered by a stubs file's word (klipper_sim_stubs.c.inc) */
} KsCmdSlot;

typedef struct KsRspSlot {
    bool have;
    bool exact;                         /* bound to a response of the dictionary with its very arguments */
    int id;
    uint8_t nargs;
    char type[KS_ARGS];
    int8_t from[KS_ARGS];               /* each argument on the line: which of the engine's */
} KsRspSlot;

enum { KS_IN_SHUTDOWN = 1 };

/*
 * ---- registration: what a family of firmware brings (docs/simulated-chip-families.md) ----
 *
 * The engine itself knows no command by name.  Each family - Klipper's own, a vendor's
 * additions, a fork's - is a file of its own that lists the commands it has a model of and the
 * responses it sends, each by its format as the firmware's dictionary has it, and registers
 * the lot under a name:
 *
 *     KS_RESPONSE(KR_THING_STATE, "thing_state oid=%c value=%u");
 *     static KsRsp *const ks_thing_rsps[] = { KR_THING_STATE, NULL };
 *     static const KsCmd ks_thing_cmds[] = {
 *         { "config_thing oid=%c pin=%u", ks_config_thing },
 *         { "query_thing oid=%c", ks_query_thing },
 *         { NULL }
 *     };
 *     KSIM_REGISTER(thing, ks_thing_cmds, ks_thing_rsps, NULL);
 *
 * and klipper_sim_families.c.inc includes the file and names the family in its list.  When a
 * chip is made, every command of its firmware's dictionary is looked up by name in the
 * families' tables, in the list's order, and bound to the first entry that has the same
 * arguments by name (their order on the line is the dictionary's; the handler gets them in the
 * order of its own format).  A command no family has stops the chip with an error that names
 * it, when it comes.
 */
typedef struct KsCmd {
    const char *format;                 /* "queue_step oid=%c interval=%u count=%hu add=%hi": a[0] is oid, a[1] interval ... */
    KsHandler *fn;
    int flags;                          /* KS_IN_SHUTDOWN: also done while the chip is shut down */
} KsCmd;

typedef struct KsRsp {
    const char *format;                 /* its arguments in the order KS_SEND() gives them; for bytes ("%*s", "%.*s"): their count */
    int slot;                           /* its place among all that are registered, from 1 (ks_register()); 0: not registered */
} KsRsp;

/* a response's handle, by which it is sent: KS_SEND(k, NAME, ...) */
#define KS_RESPONSE(NAME, FORMAT)   static KsRsp NAME[1] = { { FORMAT, 0 } }
#define KS_SLOT(R)                  ((R)->slot - 1)     /* its place in a chip's k->rsp[] */

typedef struct KsFamily {
    const char *name;
    const KsCmd *commands;              /* ended by { NULL }; NULL: none */
    KsRsp *const *responses;            /* ended by NULL; NULL: none */
    void (*init)(KSim *k);              /* a chip is made: its dictionary has been read (NULL: nothing to do) */
    /* the rest is optional, given by name after INIT: KSIM_REGISTER(thing, cmds, rsps, init, .start = ks_thing_start) */
    size_t state_size;                  /* what the family keeps of a chip: KS_STATE(k, name), zeroed before the dictionary is read */
    /* every value of the dictionary that is not itself an object, with the keys that lead to it (see KsJson) */
    void (*dict)(KSim *k, int depth, char key[4][KS_JSON_TEXT], int index, const char *text, bool is_string);
    void (*start)(KSim *k);             /* the chip starts, and starts again after a reset (its timers are gone) */
    void (*shutdown)(KSim *k);          /* the chip shuts down (after every oid's stop) */
    int (*pin)(KSim *k, int pin);       /* an end switch's pin that is the firmware's own, not the board's: its level; -1: not one */
    void (*homing)(KSim *k, bool on);   /* an end switch starts or stops homing */
    void (*step)(KSim *k, KsObj *o);    /* a stepper has made a step (its pins moved, its position counted), at k->now */
    void (*triggered)(KSim *k, KsObj *es);  /* an end switch has triggered its trsync, which is about to stop its steppers */
    void (*seen)(KSim *k, int pin);     /* the level of a pin it watches (ks_pin_watch()) changed, as the chip sees it, at k->now */
    void (*free)(KSim *k);              /* the chip is no more: what the family's state owns beyond itself is freed */
    int index;                          /* its place in the list (ks_register()) */
} KsFamily;

#define KSIM_REGISTER(NAME, COMMANDS, RESPONSES, INIT, ...) \
    static KsFamily ks_family_##NAME = { #NAME, COMMANDS, RESPONSES, INIT, ##__VA_ARGS__ }
#define KS_STATE(k, NAME)           ((k)->state[ks_family_##NAME.index])
#define KS_FAMILIES_MAX             32

/* the responses of Klipper itself, which the engine sends */
KS_RESPONSE(KR_IDENTIFY, "identify_response offset=%u data=%.*s");
KS_RESPONSE(KR_UPTIME, "uptime high=%u clock=%u");
KS_RESPONSE(KR_CLOCK, "clock clock=%u");
KS_RESPONSE(KR_CONFIG, "config is_config=%c crc=%u is_shutdown=%c move_count=%hu");
KS_RESPONSE(KR_PONG, "pong data=%*s");
KS_RESPONSE(KR_STARTING, "starting");
KS_RESPONSE(KR_SHUTDOWN, "shutdown clock=%u static_string_id=%hu");
KS_RESPONSE(KR_IS_SHUTDOWN, "is_shutdown static_string_id=%hu");
KS_RESPONSE(KR_STATS, "stats count=%u sum=%u sumsq=%u");
KS_RESPONSE(KR_STEPPER_POSITION, "stepper_position oid=%c pos=%i");
KS_RESPONSE(KR_ENDSTOP_STATE, "endstop_state oid=%c homing=%c next_clock=%u pin_value=%c");
KS_RESPONSE(KR_TRSYNC_STATE, "trsync_state oid=%c can_trigger=%c trigger_reason=%c clock=%u");
KS_RESPONSE(KR_ANALOG_IN_STATE, "analog_in_state oid=%c next_clock=%u value=%hu");
KS_RESPONSE(KR_ANALOG_IN_VALUES, "analog_in_state oid=%c next_clock=%u values=%*s");    /* (Klipper v0.14 on) */

static KsRsp *const ks_klipper_rsps[] = {
    KR_IDENTIFY, KR_UPTIME, KR_CLOCK, KR_CONFIG, KR_PONG, KR_STARTING, KR_SHUTDOWN, KR_IS_SHUTDOWN, KR_STATS,
    KR_STEPPER_POSITION, KR_ENDSTOP_STATE, KR_TRSYNC_STATE, KR_ANALOG_IN_STATE, KR_ANALOG_IN_VALUES,
    NULL
};


/* ---- what an oid can be ---- */

/*
 * A kind of oid: what a config_... command makes.  A family declares its own with KS_KIND(); what
 * it keeps of such an oid is a structure of its own, `size` bytes at o->x.  stop: at a shutdown
 * (the oid's two timers are already taken out).  free: frees what the oid owns beyond o->x.
 */
typedef struct KsObj KsObj;
typedef struct KsKind {
    const char *name;
    void (*stop)(KSim *k, KsObj *o);
    void (*free)(KsObj *o);
    size_t size;
} KsKind;

#define KS_KIND(NAME, STOP, FREE, SIZE)     static const KsKind NAME[1] = { { #NAME, STOP, FREE, SIZE } }

typedef struct KsQueued {               /* a queue_digital_out not yet begun */
    uint64_t clock;
    uint32_t on_ticks;
} KsQueued;

typedef struct KsMove {
    uint32_t interval;
    int32_t add;
    uint16_t count;
    uint8_t dir;
} KsMove;

struct KsObj {
    const KsKind *kind;
    int oid;
    KSim *k;
    KsTimer tm, tm2;
    union {
        struct {
            int pin;
            uint8_t level, def, on;             /* the pin now; its default; the output is "on" (a duty above 0) */
            uint32_t max_duration, cycle, on_ticks;
            uint64_t end_time, cycle_start;     /* by when the next update must have begun (0: no limit running) */
            KsQueued *q;
            int qlen, qcap;
        } dout;
        struct {
            int step_pin, dir_pin;
            bool both, invert, level;
            uint8_t next_dir, dir;              /* for moves queued from now on; of the move being made */
            uint64_t last;                      /* the clock of the last step made (or set by reset_step_clock) */
            int64_t pos;
            KsMove *q;
            int qhead, qlen, qcap;
            uint32_t interval, left;            /* the move being made: to its next step; steps still to make */
            int32_t add;
            int trsync;                         /* stops when this one triggers; -1 */
            bool need_reset;                    /* stopped by a trigger: moves that still come are dropped until its clock is set anew */
        } st;
        struct {
            int pin;
            bool homing;
            uint8_t pin_value, sample_count, left, reason;
            uint32_t sample_ticks, rest_ticks;
            uint64_t nextwake;
            int trsync;
            bool over;                          /* in the middle of a run of samples */
        } es;
        struct {
            bool can_trigger;
            uint8_t reason, expire_reason;
            uint32_t report_ticks;
        } ts;
        struct {
            int pin;
            uint32_t sample_ticks, rest_ticks, value;
            uint8_t sample_count, state, range_count, invalid;
            uint16_t min, max;
            uint64_t next_begin;
            bool batched;                       /* Klipper v0.14's form: readings sent bytes_per_report at a time */
            uint8_t bytes_per_report, data_count, data[48];
        } adc;
        struct {
            int rx_pin, tx_pin;
            uint32_t bit_time;
            uint8_t answer[10];
            int answer_len;
        } tmc;
        struct {
            int cs_pin;
        } spi;
        struct {
            int spi_oid;
            uint32_t rest_ticks;
            uint16_t sequence, limit_count;
            uint8_t data[50];
            int data_count;
            bool on;
        } adxl;
        struct {
            int n, pin[8];
            uint8_t invert, pressed, last, ack_count, retransmit_count, retransmit;
            uint8_t report[8];
            int nreport;
            uint32_t rest_ticks;
        } btn;
        struct {
            int pin;
            uint8_t last;
            uint32_t count, poll_ticks, sample_ticks;
            uint64_t count_clock, next_report;
        } cnt;
        struct {
            int pin;
            uint16_t size;
            uint8_t *data;
        } neo;
    } u;
    void *x;                            /* a family's own state of it (its kind's size; zeroed when the oid is made) */
};

typedef struct KsStr {
    char *text;
    int id;
} KsStr;

struct KSim {
    KsHw hw;
    char chip[32];
    /* the dictionary */
    KsCmdSlot cmd[KS_IDS];
    KsRspSlot *rsp;                     /* every registered response: by its KsRsp's slot, less 1 */
    KsStr *str;
    int nstr;
    double freq;
    int adc_max, move_count_fw;
    bool both_edge;
    bool too_close_prints;              /* "Timer too close" is a line the firmware prints, not a reason to stop */
    int too_close_id;
    bool too_close_args;                /* ... with the clocks: "Timer too close waketime = %u,timer_read_time = %u" (the CFS-C line) */
    bool too_close_counts;              /* ... counted, at most once a second: "Timer too close count=%u" (Kalico's Creator 5 builds) */
    const uint8_t *blob;                /* identify's data: the dictionary compressed, as the firmware has it */
    uint32_t blob_len;
    /* the line */
    uint8_t rx[4096];
    int rx_len;
    bool held;                          /* a command is still being done: nothing further is taken or acknowledged until it is (ks_release()) */
    uint8_t seq;                        /* the sequence number expected next */
    /* time */
    uint64_t now, arrived;              /* the clock of the event being run; of the command being run */
    KsTimer **heap;
    int nheap, heap_cap;
    KsTimer stats_tm;
    KsTimer late_tm;                    /* too_close_counts: the count's report */
    uint32_t late_count;
    uint64_t late_said;
    /* state */
    bool shutdown, configured, restarting;
    bool hung;                          /* the program is stuck for good (ks_hang()): it takes nothing, says nothing, until the chip is reset */
    int shutdown_id;
    uint32_t crc;
    KsObj **oid;
    int noid;
    int moves, move_count;              /* places of the move queue taken; how many there are */
    /*
     * the move queue's use as Creality's later firmware counts it (klipper_sim_moveq.c.inc): queue_step commands taken
     * and step moves given back since the queue was last made empty, how often it was made empty, the most places taken
     * since, the places taken when move_queue_status last said so, how many of those were sent
     */
    uint32_t step_taken, step_given, move_epoch, move_peak, move_said, move_seq;
    uint8_t pin_level[256];             /* what each pin was last driven to */
    /* the pins by name, as the dictionary lists them ("PA0": from 0 on, 16 of them), and those the firmware sets as it starts */
    struct {
        char name[16];
        int start, count;
    } pins[48];
    int npins;
    char initial_pins[128];
    const uint8_t *arg_bytes[KS_ARGS];  /* the command being run: each argument of bytes, in the handler's order (its count is in a[]) */
    const char *doing;                  /* the command being run */
    const KsCmdSlot *cur;               /* ... its slot */
    struct KsStubs *stubs;              /* the stubs file given with the dictionary (klipper_sim_stubs.c.inc); NULL: none */
    char error[160];                    /* why it stopped, for whoever asks */
    uint64_t steps, commands, too_close;
    char mcu[32];                       /* the dictionary's MCU */
    int pwm_max;                        /* ... and PWM_MAX */
    bool step_pulse;                    /* a step of a both-edge stepper goes to the board as a whole pulse (a family says so: its "pins" are the firmware's own) */
    /* inputs a family watches for a change of level (ks_pin_watch(); the board tells, ksim_pin_seen()), those that changed */
    uint64_t watch[4], seen[4];
    KsTimer seen_tm;
    bool running;                       /* in ksim_run() or ksim_rx(): what the board tells now waits for its timer */
    void *state[KS_FAMILIES_MAX];       /* each family's own state of this chip (KS_STATE()) */
};

/* ---- small things ---- */

static uint16_t ks_crc16(const uint8_t *p, int n)
{
    uint16_t crc = 0xffff;
    int i;

    for (i = 0; i < n; i++) {
        uint8_t b = p[i] ^ (crc & 0xff);

        b ^= b << 4;
        crc = ((uint16_t)b << 8 | crc >> 8) ^ (b >> 4) ^ ((uint16_t)b << 3);
    }
    return crc;
}

/* a number as the protocol packs it: seven bits a byte, the top bit "more follows", the first byte's bits 5 and 6 both set: negative */
static int ks_put_vlq(uint8_t *p, int64_t value)
{
    int32_t v = (int32_t)value;
    int n = 0;

    if (v >= 0xc000000 || v < -0x4000000) {
        p[n++] = (v >> 28 & 0x7f) | 0x80;
    }
    if (v >= 0x180000 || v < -0x80000) {
        p[n++] = (v >> 21 & 0x7f) | 0x80;
    }
    if (v >= 0x3000 || v < -0x1000) {
        p[n++] = (v >> 14 & 0x7f) | 0x80;
    }
    if (v >= 0x60 || v < -0x20) {
        p[n++] = (v >> 7 & 0x7f) | 0x80;
    }
    p[n++] = v & 0x7f;
    return n;
}

static bool ks_get_vlq(const uint8_t *p, int n, int *i, int64_t *v)
{
    uint8_t c;
    int64_t x;

    if (*i >= n) {
        return false;
    }
    c = p[(*i)++];
    x = c & 0x7f;
    if ((c & 0x60) == 0x60) {
        x |= -0x20;
    }
    while (c & 0x80) {
        if (*i >= n) {
            return false;
        }
        c = p[(*i)++];
        x = x * 128 + (c & 0x7f);
    }
    *v = (int32_t)x;
    return true;
}

static void ks_say(KSim *k, const char *fmt, ...)
{
    char text[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (k->hw.say) {
        k->hw.say(k->hw.opaque, text);
    }
}

static void ks_pin_out(KSim *k, int pin, int level)
{
    k->pin_level[pin & 0xff] = level > 0;
    k->hw.pin_out(k->hw.opaque, pin, level);
}

/* a family watches an input for a change of level (its hook .seen), as an interrupt on the pin's edges would; or no longer */
static void ks_pin_watch(KSim *k, int pin, bool on)
{
    uint64_t bit = 1ull << (pin & 63);

    k->watch[pin >> 6 & 3] = on ? k->watch[pin >> 6 & 3] | bit : k->watch[pin >> 6 & 3] & ~bit;
    k->seen[pin >> 6 & 3] &= ~bit;
}

/* a pin's number by its name ("PB5"; "PA0" from 0 on, 16 of them, is PA0 to PA15); -1: no such pin */
static int ks_pin_number(const KSim *k, const char *name, size_t len)
{
    size_t letters = 0;
    int i;

    while (letters < len && (name[letters] < '0' || name[letters] > '9')) {
        letters++;
    }
    for (i = 0; i < k->npins; i++) {
        const char *n = k->pins[i].name;
        size_t nl = strcspn(n, "0123456789");

        if (strlen(n) == len && !strncmp(n, name, len)) {
            return k->pins[i].start;
        }
        if (nl == letters && letters < len && n[nl] && !strncmp(n, name, letters)) {
            int at = atoi(name + letters) - atoi(n + nl);

            if (at >= 0 && at < k->pins[i].count) {
                return k->pins[i].start + at;
            }
        }
    }
    return -1;
}

/* a clock from the line: the 64-bit clock nearest to now that ends in those 32 bits */
static uint64_t ks_clock64(KSim *k, uint32_t c)
{
    return k->now + (int64_t)(int32_t)(c - (uint32_t)k->now);
}

static uint64_t ks_us(KSim *k, double us)
{
    return (uint64_t)(us * k->freq / 1e6 + 0.5);
}

/* ---- the heap of timers ---- */

static void ks_heap_put(KSim *k, int i, KsTimer *tm)
{
    k->heap[i] = tm;
    tm->at = i + 1;
}

static void ks_heap_up(KSim *k, int i)
{
    KsTimer *tm = k->heap[i];

    while (i > 0 && k->heap[(i - 1) / 2]->t > tm->t) {
        ks_heap_put(k, i, k->heap[(i - 1) / 2]);
        i = (i - 1) / 2;
    }
    ks_heap_put(k, i, tm);
}

static void ks_heap_down(KSim *k, int i)
{
    KsTimer *tm = k->heap[i];

    for (;;) {
        int c = 2 * i + 1;

        if (c >= k->nheap) {
            break;
        }
        if (c + 1 < k->nheap && k->heap[c + 1]->t < k->heap[c]->t) {
            c++;
        }
        if (k->heap[c]->t >= tm->t) {
            break;
        }
        ks_heap_put(k, i, k->heap[c]);
        i = c;
    }
    ks_heap_put(k, i, tm);
}

static void ks_timer_del(KSim *k, KsTimer *tm)
{
    int i = tm->at - 1;

    if (i < 0) {
        return;
    }
    tm->at = 0;
    k->nheap--;
    if (i < k->nheap) {
        ks_heap_put(k, i, k->heap[k->nheap]);
        ks_heap_up(k, i);
        ks_heap_down(k, k->heap[k->nheap]->at - 1);
    }
}

static void ks_timer_set(KSim *k, KsTimer *tm, uint64_t t)
{
    if (tm->at) {
        ks_timer_del(k, tm);
    }
    if (k->nheap == k->heap_cap) {
        k->heap_cap = k->heap_cap ? 2 * k->heap_cap : 64;
        k->heap = realloc(k->heap, k->heap_cap * sizeof(*k->heap));
    }
    tm->t = t;
    ks_heap_put(k, k->nheap, tm);
    k->nheap++;
    ks_heap_up(k, k->nheap - 1);
}

/* ---- sending ---- */

static void ks_send_block(KSim *k, const uint8_t *msg, int len)
{
    uint8_t b[KS_BLOCK_MAX];
    uint16_t crc;

    if (len + 5 > KS_BLOCK_MAX) {
        return;
    }
    b[0] = len + 5;
    b[1] = 0x10 | (k->seq & 0xf);
    if (len) {
        memcpy(b + 2, msg, len);
    }
    crc = ks_crc16(b, len + 2);
    b[len + 2] = crc >> 8;
    b[len + 3] = crc & 0xff;
    b[len + 4] = 0x7e;
    k->hw.send(k->hw.opaque, b, len + 5);
}

static void ks_shutdown(KSim *k, const char *why);

/*
 * The program is stuck for good, as a firmware caught in a loop with its interrupts off: it makes no further step,
 * reads nothing from its line and says nothing (no "shutdown" either - Klipper finds the chip gone: "Lost communication
 * with MCU").  Its outputs stay as they are.  Only a reset of the chip ends it (ksim_restart()).
 */
static void ks_hang(KSim *k, const char *why)
{
    if (!k->hung) {
        k->hung = true;
        ks_say(k, "the program hangs: %s", why);
    }
}
static void ks_hold(KSim *k);
static void ks_release(KSim *k);

/* a response's place in this chip's dictionary (one that was never registered: a place that says "not there") */
static KsRspSlot *ks_rsp_slot(KSim *k, const KsRsp *which)
{
    static KsRspSlot none;

    return which->slot ? &k->rsp[KS_SLOT(which)] : &none;
}

/* does this firmware's dictionary have the response? */
static bool ks_have(KSim *k, const KsRsp *which)
{
    return ks_rsp_slot(k, which)->have;
}

/* a response: `v` are its arguments in the order of its format (for bytes: their count), `data` its bytes */
static void ks_send_slot(KSim *k, const KsRspSlot *r, const int64_t *v, const uint8_t *data, int dlen);

static void ks_send(KSim *k, const KsRsp *which, const int64_t *v, const uint8_t *data, int dlen)
{
    const KsRspSlot *r = ks_rsp_slot(k, which);

    if (!r->have) {
        if (which != KR_SHUTDOWN && which != KR_IS_SHUTDOWN && !k->shutdown) {
            snprintf(k->error, sizeof(k->error), "this firmware's dictionary has no \"%.*s\" for the simulated chip to answer with",
                     (int)strcspn(which->format, " "), which->format);
            ks_say(k, "%s", k->error);
            ks_shutdown(k, "Command request");
        }
        return;
    }
    ks_send_slot(k, r, v, data, dlen);
}

/* ... by its place in the chip's dictionary */
static void ks_send_slot(KSim *k, const KsRspSlot *r, const int64_t *v, const uint8_t *data, int dlen)
{
    uint8_t m[KS_BLOCK_MAX + 16];
    int n, i;

    n = ks_put_vlq(m, r->id);
    for (i = 0; i < r->nargs; i++) {
        if (r->type[i] == 's') {
            int len = dlen;

            if (n + 1 + len > KS_BLOCK_MAX - 5) {
                len = KS_BLOCK_MAX - 5 - n - 1;
            }
            m[n++] = len;
            memcpy(m + n, data, len);
            n += len;
        } else {
            if (n + 5 > KS_BLOCK_MAX - 5) {
                return;
            }
            n += ks_put_vlq(m + n, r->from[i] >= 0 ? v[r->from[i]] : 0);
        }
    }
    ks_send_block(k, m, n);
}

#define KS_SEND(k, which, ...) ks_send(k, which, (const int64_t[]){ __VA_ARGS__ }, NULL, 0)

/* a response with more than one argument of bytes: bytes[j] is the j-th argument's (in the order of its format), v[j] its count */
static void ks_send_bytes(KSim *k, const KsRsp *which, const int64_t *v, const uint8_t *const *bytes)
{
    const KsRspSlot *r = ks_rsp_slot(k, which);
    uint8_t m[KS_BLOCK_MAX + 16];
    int n, i;

    if (!r->have) {
        ks_send(k, which, v, NULL, 0);          /* (says what is missing) */
        return;
    }
    n = ks_put_vlq(m, r->id);
    for (i = 0; i < r->nargs; i++) {
        int j = r->from[i];

        if (r->type[i] == 's') {
            int len = j >= 0 ? (int)v[j] : 0;

            if (n + 1 + len > KS_BLOCK_MAX - 5) {
                len = KS_BLOCK_MAX - 5 - n - 1;
            }
            m[n++] = len;
            if (len > 0) {
                memcpy(m + n, bytes[j], len);
            }
            n += len;
        } else {
            if (n + 5 > KS_BLOCK_MAX - 5) {
                return;
            }
            n += ks_put_vlq(m + n, j >= 0 ? v[j] : 0);
        }
    }
    ks_send_block(k, m, n);
}

static int ks_string_id(KSim *k, const char *text)
{
    int i;

    for (i = 0; i < k->nstr; i++) {
        if (!strcmp(k->str[i].text, text)) {
            return k->str[i].id;
        }
    }
    return -1;
}

static void ks_obj_stop(KSim *k, KsObj *o);
static void ks_families_shutdown(KSim *k);
static void ks_moveq_taken(KSim *k);
static void ks_moveq_empty(KSim *k);
static int64_t ks_moveq_config_count(KSim *k);
static int ks_own_pin(KSim *k, int pin);
static void ks_families_homing(KSim *k, bool on);
static void ks_families_step(KSim *k, KsObj *o);
static void ks_families_triggered(KSim *k, KsObj *es);

/* the chip stops, as the firmware's shutdown(): every output to its default, nothing moves, and it says why */
static void ks_shutdown(KSim *k, const char *why)
{
    int i, id = ks_string_id(k, why);

    if (k->shutdown) {
        return;
    }
    k->shutdown = true;
    k->shutdown_id = id >= 0 ? id : 0xffff;
    if (!k->error[0]) {
        snprintf(k->error, sizeof(k->error), "%s", why);
    }
    ks_say(k, "shutdown: %s", k->error);
    for (i = 0; i < k->noid; i++) {
        if (k->oid[i]) {
            ks_obj_stop(k, k->oid[i]);
        }
    }
    k->moves = 0;
    ks_moveq_empty(k);
    ks_families_shutdown(k);
    KS_SEND(k, KR_SHUTDOWN, (uint32_t)k->now, k->shutdown_id);
    ks_release(k);
}

/* the text of the error for a command without a model; the dictionary given to the engine has it as a static string (ks_dict_augment()) */
static void ks_no_model_text(char *out, size_t size, const char *command, const char *chip)
{
    snprintf(out, size, "%s: no model in the simulated chip - set chip.%s=emulated", command, chip);
}

static void ks_no_model(KSim *k, const char *command)
{
    char text[160];

    ks_no_model_text(text, sizeof(text), command, k->chip);
    snprintf(k->error, sizeof(k->error), "%s", text);
    ks_shutdown(k, text);
}

/*
 * Something was to happen at `clock`, and the command that says so came after it.  A real chip
 * says "Timer too close": Klipper's stops; Creality's firmware prints it and does the thing
 * late.  The dictionary says which this firmware is.  True: go on, late.
 */
static void ks_late_event(KSim *k, KsTimer *tm)
{
    uint8_t m[16];
    int n = ks_put_vlq(m, k->too_close_id);

    n += ks_put_vlq(m + n, k->late_count);
    ks_send_block(k, m, n);
    k->late_count = 0;
    k->late_said = k->now;
}

static bool ks_too_close(KSim *k, uint64_t clock)
{
    if (clock >= k->arrived) {
        return true;
    }
    if (k->too_close++ < 20) {
        ks_say(k, "late: \"%s\" came %.3f ms after what it schedules", k->doing ? k->doing : "?", (double)(k->arrived - clock) * 1000 / k->freq);
    }
    if (k->too_close_counts) {
        /*
         * Kalico's Creator 5 builds (d949eb53, src/sched.c): a timer whose time has passed runs
         * at once instead of the chip stopping, and late_timer_task says how many there were, at
         * most once a second (ks_late_event())
         */
        k->late_count++;
        if (!k->late_tm.at) {
            uint64_t at = k->late_said + (uint64_t)k->freq;

            ks_timer_set(k, &k->late_tm, at > k->now ? at : k->now);
        }
        return true;
    }
    if (k->too_close_prints) {
        uint8_t m[16];
        int n = ks_put_vlq(m, k->too_close_id);

        if (k->too_close_args) {
            n += ks_put_vlq(m + n, (uint32_t)clock);
            n += ks_put_vlq(m + n, (uint32_t)k->arrived);
        }
        ks_send_block(k, m, n);
        return true;
    }
    ks_shutdown(k, "Timer too close");
    return false;
}

/* ---- oids ---- */

static KsObj *ks_obj(KSim *k, int64_t oid, const KsKind *kind)
{
    if (oid < 0 || oid >= k->noid || !k->oid[oid] || k->oid[oid]->kind != kind) {
        ks_shutdown(k, "Invalid oid type");
        return NULL;
    }
    return k->oid[oid];
}

static KsObj *ks_obj_new(KSim *k, int64_t oid, const KsKind *kind)
{
    KsObj *o;

    if (oid < 0 || oid >= k->noid || k->oid[oid]) {
        ks_shutdown(k, "Can't assign oid");
        return NULL;
    }
    if (k->configured) {
        ks_shutdown(k, "Already finalized");
        return NULL;
    }
    o = calloc(1, sizeof(*o));
    if (kind->size) {
        o->x = calloc(1, kind->size);
    }
    o->kind = kind;
    o->oid = oid;
    o->k = k;
    o->tm.obj = o->tm2.obj = o;
    k->oid[oid] = o;
    return o;
}

static void ks_stepper_halt(KSim *k, KsObj *o)
{
    ks_timer_del(k, &o->tm);
    k->moves -= o->u.st.qlen;
    k->step_given += o->u.st.qlen;
    o->u.st.qlen = o->u.st.qhead = 0;
    o->u.st.left = 0;
}

static void ks_dout_set(KSim *k, KsObj *o, int level)
{
    o->u.dout.level = level;
    ks_pin_out(k, o->u.dout.pin, level);
}

/* ---- the kinds of oid Klipper itself has: what each does at a shutdown, what it owns ---- */

static void ks_dout_stop(KSim *k, KsObj *o)
{
    o->u.dout.qlen = 0;
    o->u.dout.on = false;
    o->u.dout.end_time = 0;
    ks_dout_set(k, o, o->u.dout.def);
}

static void ks_dout_free(KsObj *o)
{
    free(o->u.dout.q);
}

static void ks_stepper_free(KsObj *o)
{
    free(o->u.st.q);
}

static void ks_endstop_stop(KSim *k, KsObj *o)
{
    o->u.es.homing = false;
}

static void ks_trsync_stop(KSim *k, KsObj *o)
{
    o->u.ts.can_trigger = false;
}

KS_KIND(KO_DIGITAL_OUT, ks_dout_stop, ks_dout_free, 0);
KS_KIND(KO_STEPPER, ks_stepper_halt, ks_stepper_free, 0);
KS_KIND(KO_ENDSTOP, ks_endstop_stop, NULL, 0);
KS_KIND(KO_TRSYNC, ks_trsync_stop, NULL, 0);
KS_KIND(KO_ANALOG_IN, NULL, NULL, 0);

/* at a shutdown */
static void ks_obj_stop(KSim *k, KsObj *o)
{
    ks_timer_del(k, &o->tm);
    ks_timer_del(k, &o->tm2);
    if (o->kind->stop) {
        o->kind->stop(k, o);
    }
}

static void ks_obj_free(KsObj *o)
{
    if (o->kind->free) {
        o->kind->free(o);
    }
    free(o->x);
    free(o);
}

/*
 * Klipper's config_reset, for a family whose firmware has it (klipper_sim_oams.c.inc): what was
 * configured is gone - the oids, the CRC, the move queue's count - and a shutdown is cleared.  The
 * line (its sequence) and the clock go on, as in the firmware, which does not restart.
 */
static void ks_config_clear(KSim *k)
{
    int i;

    for (i = 0; i < k->noid; i++) {
        if (k->oid[i]) {
            ks_obj_stop(k, k->oid[i]);
            ks_obj_free(k->oid[i]);
        }
    }
    free(k->oid);
    k->oid = NULL;
    k->noid = 0;
    k->configured = k->shutdown = false;
    k->crc = 0;
    k->moves = k->move_count = 0;
    k->error[0] = 0;
}

/* ---- the basics ---- */

static void ks_identify(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    uint32_t offset = a[0], count = a[1];

    if (offset > k->blob_len) {
        offset = k->blob_len;
    }
    if (count > 40) {
        count = 40;
    }
    if (count > k->blob_len - offset) {
        count = k->blob_len - offset;
    }
    ks_send(k, KR_IDENTIFY, (const int64_t[]){ a[0], count }, k->blob + offset, count);
}

static void ks_get_uptime(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_SEND(k, KR_UPTIME, (uint32_t)(k->now >> 32), (uint32_t)k->now);
}

static void ks_get_clock(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_SEND(k, KR_CLOCK, (uint32_t)k->now);
}

static void ks_get_config(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KS_SEND(k, KR_CONFIG, k->configured, k->crc, k->shutdown, ks_moveq_config_count(k));
}

static void ks_allocate_oids(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    if (k->oid || a[0] < 0 || a[0] > KS_OIDS) {
        ks_shutdown(k, "oids already allocated");
        return;
    }
    k->noid = a[0];
    k->oid = calloc(k->noid + 1, sizeof(*k->oid));
}

static void ks_finalize_config(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    if (k->configured) {
        ks_shutdown(k, "Already finalized");
        return;
    }
    k->configured = true;
    k->crc = a[0];
    k->move_count = k->move_count_fw;
    ks_moveq_empty(k);
}

static void ks_clear_shutdown(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    if (!k->shutdown) {
        ks_shutdown(k, "Shutdown cleared when not shutdown");
        return;
    }
    k->shutdown = false;
    k->error[0] = 0;
}

static void ks_emergency_stop(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_shutdown(k, "Command request");
}

static void ks_reset(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    k->restarting = true;
    if (k->hw.restart) {
        k->hw.restart(k->hw.opaque);
    }
}

static void ks_debug_nop(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
}

static void ks_debug_ping(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_send(k, KR_PONG, (const int64_t[]){ dlen }, data, dlen);
}

/*
 * "stats": every five seconds the firmware says how long its tasks took (a count of runs, the
 * sum of their durations and of the squares).  Klipper only logs it ("mcu_awake").  A model has
 * no tasks: a steady small figure, 1000 runs of 10 us.
 */
static void ks_stats_event(KSim *k, KsTimer *tm)
{
    uint64_t run = ks_us(k, 10);

    KS_SEND(k, KR_STATS, 1000, 1000 * run, run * run * 1000 / 256);
    ks_timer_set(k, tm, tm->t + ks_us(k, 5e6));
}

/* ---- digital outputs, and their slow PWM ---- */

static void ks_dout_event(KSim *k, KsTimer *tm);

static void ks_config_digital_out(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_DIGITAL_OUT);

    if (!o) {
        return;
    }
    o->tm.fn = ks_dout_event;
    o->u.dout.pin = a[1];
    o->u.dout.def = !!a[3];
    o->u.dout.max_duration = a[4];
    ks_dout_set(k, o, !!a[2]);
}

static void ks_set_digital_out(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_pin_out(k, a[0], !!a[1]);
}

static void ks_set_pwm_cycle(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_DIGITAL_OUT);

    if (!o) {
        return;
    }
    if (o->u.dout.qlen) {
        ks_shutdown(k, "Can not set soft pwm cycle ticks while updates pending");
        return;
    }
    o->u.dout.cycle = a[1];
}

/* the next thing this output does: a queued update that begins, an edge of its PWM, or its time running out */
static void ks_dout_arm(KSim *k, KsObj *o, uint64_t edge)
{
    uint64_t t = edge;

    if (o->u.dout.qlen && o->u.dout.q[0].clock < t) {
        t = o->u.dout.q[0].clock;
    }
    if (o->u.dout.end_time && o->u.dout.end_time < t) {
        t = o->u.dout.end_time;
    }
    if (t == UINT64_MAX) {
        ks_timer_del(k, &o->tm);
    } else {
        ks_timer_set(k, &o->tm, t);
    }
}

static void ks_dout_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    uint64_t edge = UINT64_MAX;

    if (o->u.dout.qlen && o->u.dout.q[0].clock <= k->now) {
        KsQueued q = o->u.dout.q[0];
        bool on = q.on_ticks > 0;

        memmove(o->u.dout.q, o->u.dout.q + 1, --o->u.dout.qlen * sizeof(q));
        k->moves--;
        o->u.dout.on_ticks = q.on_ticks;
        o->u.dout.on = on;
        o->u.dout.cycle_start = q.clock;
        /* an output held away from its default must be told again before max_duration is over */
        o->u.dout.end_time = o->u.dout.max_duration && on != o->u.dout.def ? q.clock + o->u.dout.max_duration : 0;
        ks_dout_set(k, o, on);
    } else if (o->u.dout.end_time && o->u.dout.end_time <= k->now) {
        ks_shutdown(k, "Missed scheduling of next digital out event");
        return;
    } else if (o->u.dout.on && o->u.dout.cycle && o->u.dout.on_ticks < o->u.dout.cycle) {
        /* an edge of the PWM: on at each cycle's start, off on_ticks later */
        uint64_t in = (k->now - o->u.dout.cycle_start) % o->u.dout.cycle;

        ks_dout_set(k, o, in < o->u.dout.on_ticks);
    }
    if (o->u.dout.on && o->u.dout.cycle && o->u.dout.on_ticks < o->u.dout.cycle) {
        uint64_t in = (k->now - o->u.dout.cycle_start) % o->u.dout.cycle;

        edge = k->now + (in < o->u.dout.on_ticks ? o->u.dout.on_ticks - in : o->u.dout.cycle - in);
    }
    ks_dout_arm(k, o, edge);
}

static void ks_queue_digital_out(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_DIGITAL_OUT);
    uint64_t clock = ks_clock64(k, a[1]);

    if (!o) {
        return;
    }
    if (o->u.dout.end_time && clock > o->u.dout.end_time) {
        ks_shutdown(k, "Scheduled digital out event will exceed max_duration");
        return;
    }
    if (!o->u.dout.qlen && !ks_too_close(k, clock)) {
        return;
    }
    if (clock < k->now) {
        clock = k->now;
    }
    if (++k->moves > k->move_count) {
        ks_shutdown(k, "Move queue overflow");
        return;
    }
    ks_moveq_taken(k);
    if (o->u.dout.qlen == o->u.dout.qcap) {
        o->u.dout.qcap = o->u.dout.qcap ? 2 * o->u.dout.qcap : 8;
        o->u.dout.q = realloc(o->u.dout.q, o->u.dout.qcap * sizeof(KsQueued));
    }
    o->u.dout.q[o->u.dout.qlen++] = (KsQueued){ clock, (uint32_t)a[2] };
    if (!o->tm.at || o->tm.t > clock) {
        ks_timer_set(k, &o->tm, clock);
    }
}

static void ks_update_digital_out(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_DIGITAL_OUT);

    if (!o) {
        return;
    }
    if (o->u.dout.qlen) {
        ks_shutdown(k, "update_digital_out not valid with active queue");
        return;
    }
    o->u.dout.on = !!a[1];
    o->u.dout.on_ticks = a[1] ? UINT32_MAX : 0;
    o->u.dout.end_time = o->u.dout.max_duration && o->u.dout.on != o->u.dout.def ? k->now + o->u.dout.max_duration : 0;
    ks_dout_set(k, o, !!a[1]);
    ks_dout_arm(k, o, UINT64_MAX);
}

/* ---- steppers ---- */

static void ks_trsync_trigger_now(KSim *k, KsObj *ts, int reason);

static void ks_step_make(KSim *k, KsObj *o)
{
    if (o->u.st.both && k->step_pulse) {
        ks_pin_out(k, o->u.st.step_pin, 1);
        ks_pin_out(k, o->u.st.step_pin, 0);
    } else if (o->u.st.both) {
        ks_pin_out(k, o->u.st.step_pin, !k->pin_level[o->u.st.step_pin & 0xff]);
    } else {
        ks_pin_out(k, o->u.st.step_pin, !o->u.st.invert);
        ks_pin_out(k, o->u.st.step_pin, o->u.st.invert);
    }
    o->u.st.pos += o->u.st.dir ? 1 : -1;
    k->steps++;
    ks_families_step(k, o);
}

/* the next queued move becomes the one being made; false: none waits */
static bool ks_step_load(KSim *k, KsObj *o)
{
    KsMove *m;

    if (!o->u.st.qlen) {
        return false;
    }
    m = &o->u.st.q[o->u.st.qhead];
    o->u.st.qhead = (o->u.st.qhead + 1) % o->u.st.qcap;
    o->u.st.qlen--;
    k->moves--;
    k->step_given++;
    o->u.st.interval = m->interval;
    o->u.st.add = m->add;
    o->u.st.left = m->count;
    o->u.st.dir = m->dir;
    if (k->pin_level[o->u.st.dir_pin & 0xff] != m->dir) {
        ks_pin_out(k, o->u.st.dir_pin, m->dir);     /* (the pin as it stands: Creality's probe steps the same motor by itself) */
    }
    return true;
}

static void ks_step_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;

    ks_step_make(k, o);
    o->u.st.last = tm->t;
    o->u.st.interval += o->u.st.add;
    if (!--o->u.st.left && !ks_step_load(k, o)) {
        return;
    }
    ks_timer_set(k, tm, o->u.st.last + o->u.st.interval);
}

static void ks_config_stepper(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_STEPPER);

    if (!o) {
        return;
    }
    o->tm.fn = ks_step_event;
    o->u.st.step_pin = a[1];
    o->u.st.dir_pin = a[2];
    /* invert_step below 0: a step at every edge, where the firmware can (STEPPER_BOTH_EDGE / STEPPER_STEP_BOTH_EDGE) */
    o->u.st.both = a[3] < 0 && k->both_edge;
    o->u.st.invert = a[3] > 0;
    o->u.st.level = o->u.st.invert;
    o->u.st.trsync = -1;
    o->u.st.dir = 0;
    ks_pin_out(k, o->u.st.step_pin, o->u.st.level);
    ks_pin_out(k, o->u.st.dir_pin, 0);
}

static void ks_queue_step(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_STEPPER);
    KsMove m = { (uint32_t)a[1], (int32_t)(int16_t)a[3], (uint16_t)a[2], 0 };

    if (!o) {
        return;
    }
    if (!m.count) {
        ks_shutdown(k, "Invalid count parameter");
        return;
    }
    if (o->u.st.need_reset) {
        /* (taken and given back at once, as far as the firmware's counts go) */
        k->step_taken++;
        k->step_given++;
        return;
    }
    m.dir = o->u.st.next_dir;
    if (++k->moves > k->move_count) {
        ks_shutdown(k, "Move queue overflow");
        return;
    }
    k->step_taken++;
    ks_moveq_taken(k);
    if (o->u.st.qlen == o->u.st.qcap) {
        int cap = o->u.st.qcap ? 2 * o->u.st.qcap : 64, i;
        KsMove *q = malloc(cap * sizeof(*q));

        for (i = 0; i < o->u.st.qlen; i++) {
            q[i] = o->u.st.q[(o->u.st.qhead + i) % o->u.st.qcap];
        }
        free(o->u.st.q);
        o->u.st.q = q;
        o->u.st.qhead = 0;
        o->u.st.qcap = cap;
    }
    o->u.st.q[(o->u.st.qhead + o->u.st.qlen++) % o->u.st.qcap] = m;
    if (!o->u.st.left) {
        /* the stepper stands: this move begins, its first step one interval after the last step's clock */
        /* (the chip's clock is 32 bits: after "reset_step_clock clock=0" the interval alone says when) */
        uint64_t first = ks_clock64(k, (uint32_t)o->u.st.last + m.interval);

        if (!ks_too_close(k, first)) {
            return;
        }
        ks_step_load(k, o);
        ks_timer_set(k, &o->tm, first < k->now ? k->now : first);
    }
}

static void ks_set_next_step_dir(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_STEPPER);

    if (o) {
        o->u.st.next_dir = !!a[1];
    }
}

static void ks_reset_step_clock(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_STEPPER);

    if (!o) {
        return;
    }
    if (o->u.st.left) {
        ks_shutdown(k, "Can't reset time when stepper active");
        return;
    }
    o->u.st.last = ks_clock64(k, a[1]);
    o->u.st.need_reset = false;
}

static void ks_stepper_get_position(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_STEPPER);

    if (o) {
        KS_SEND(k, KR_STEPPER_POSITION, a[0], (int32_t)o->u.st.pos);
    }
}

static void ks_stepper_stop_on_trigger(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_STEPPER);

    if (o && ks_obj(k, a[1], KO_TRSYNC)) {
        o->u.st.trsync = a[1];
    }
}

/* ---- trsync: several things that stop together ---- */

static void ks_trsync_report_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;

    KS_SEND(k, KR_TRSYNC_STATE, o->oid, 1, 0, (uint32_t)k->now);
    if (o->u.ts.report_ticks) {
        ks_timer_set(k, tm, tm->t + o->u.ts.report_ticks);
    }
}

static void ks_trsync_expire_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;

    ks_trsync_trigger_now(k, o, o->u.ts.expire_reason);
}

/* it triggers: what hangs on it stops.  False: it had already */
static bool ks_trsync_do(KSim *k, KsObj *ts, int reason)
{
    int i;

    if (!ts->u.ts.can_trigger) {
        return false;
    }
    ts->u.ts.can_trigger = false;
    ts->u.ts.reason = reason;
    ks_timer_del(k, &ts->tm);
    ks_timer_del(k, &ts->tm2);
    for (i = 0; i < k->noid; i++) {
        KsObj *o = k->oid[i];

        if (o && o->kind == KO_STEPPER && o->u.st.trsync == ts->oid) {
            /* the moves Klipper sent before it knew are not made: it reads the position and sets the clock anew first */
            ks_stepper_halt(k, o);
            o->u.st.trsync = -1;
            o->u.st.need_reset = true;
        } else if (o && o->kind == KO_ENDSTOP && o->u.es.homing && o->u.es.trsync == ts->oid) {
            o->u.es.homing = false;
            ks_timer_del(k, &o->tm);
        }
    }
    return true;
}

static void ks_trsync_trigger_now(KSim *k, KsObj *ts, int reason)
{
    if (ks_trsync_do(k, ts, reason)) {
        KS_SEND(k, KR_TRSYNC_STATE, ts->oid, 0, reason, (uint32_t)k->now);
    }
}

static void ks_config_trsync(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_TRSYNC);

    if (o) {
        o->tm.fn = ks_trsync_report_event;
        o->tm2.fn = ks_trsync_expire_event;
    }
}

static void ks_trsync_start(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_TRSYNC);
    uint64_t clock = ks_clock64(k, a[1]);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    ks_timer_del(k, &o->tm2);
    o->u.ts.can_trigger = true;
    o->u.ts.reason = 0;
    o->u.ts.report_ticks = a[2];
    o->u.ts.expire_reason = a[3];
    if (o->u.ts.report_ticks) {
        if (!ks_too_close(k, clock)) {
            return;
        }
        ks_timer_set(k, &o->tm, clock < k->now ? k->now : clock);
    }
}

static void ks_trsync_set_timeout(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_TRSYNC);
    uint64_t clock = ks_clock64(k, a[1]);

    if (o && o->u.ts.can_trigger) {
        ks_timer_set(k, &o->tm2, clock < k->now ? k->now : clock);
    }
}

static void ks_trsync_trigger(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_TRSYNC);

    if (!o) {
        return;
    }
    ks_trsync_do(k, o, a[1]);           /* stopped by the printer's computer: its own report is the answer */
    KS_SEND(k, KR_TRSYNC_STATE, a[0], 0, o->u.ts.reason, 0);
}

/* ---- end switches ---- */

/* an end switch's pin: a real one, or one the firmware makes itself (a family's: ks_own_pin()) */
static int ks_endstop_pin(KSim *k, int pin)
{
    int v = ks_own_pin(k, pin);

    return v >= 0 ? v : k->hw.pin_in(k->hw.opaque, pin);
}

static void ks_endstop_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    int val = ks_endstop_pin(k, o->u.es.pin);

    if (!o->u.es.over) {
        /* a look every rest_ticks; the one after the look that matched is kept (endstop_query_state's next_clock) */
        if (!!val != !!o->u.es.pin_value) {
            ks_timer_set(k, tm, tm->t + o->u.es.rest_ticks);
            return;
        }
        o->u.es.nextwake = tm->t + o->u.es.rest_ticks;
        o->u.es.over = true;
        o->u.es.left = o->u.es.sample_count;
    } else if (!!val != !!o->u.es.pin_value) {
        /* not held: back to looking */
        o->u.es.over = false;
        ks_timer_set(k, tm, o->u.es.nextwake > tm->t ? o->u.es.nextwake : tm->t + o->u.es.rest_ticks);
        return;
    }
    if (o->u.es.left <= 1) {
        KsObj *ts = o->u.es.trsync >= 0 && o->u.es.trsync < k->noid ? k->oid[o->u.es.trsync] : NULL;

        o->u.es.homing = o->u.es.over = false;
        if (ts && ts->kind == KO_TRSYNC) {
            ks_families_triggered(k, o);
            ks_trsync_trigger_now(k, ts, o->u.es.reason);
        }
        return;
    }
    o->u.es.left--;
    ks_timer_set(k, tm, tm->t + o->u.es.sample_ticks);
}

static void ks_config_endstop(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_ENDSTOP);

    if (o) {
        o->tm.fn = ks_endstop_event;
        o->u.es.pin = a[1];
        if (ks_own_pin(k, a[1]) < 0) {
            k->hw.pin_input(k->hw.opaque, a[1], !!a[2]);
        }
    }
}

static void ks_endstop_home(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ENDSTOP);
    uint64_t clock = ks_clock64(k, a[1]);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    o->u.es.homing = o->u.es.over = false;
    ks_families_homing(k, a[3] != 0);
    if (!a[3]) {
        return;                         /* sample_count 0: homing is off */
    }
    o->u.es.sample_ticks = a[2];
    o->u.es.sample_count = a[3];
    o->u.es.rest_ticks = a[4] ? a[4] : 1;
    o->u.es.pin_value = a[5];
    o->u.es.trsync = a[6];
    o->u.es.reason = a[7];
    if (!ks_too_close(k, clock)) {
        return;
    }
    o->u.es.homing = true;
    ks_timer_set(k, &o->tm, clock < k->now ? k->now : clock);
}

static void ks_endstop_query_state(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ENDSTOP);

    if (o) {
        /*
         * next_clock: the look after the one that first matched, as the firmware keeps it - the
         * printer's computer takes the trigger's time as that less rest_ticks (Klipper's
         * MCU_endstop.home_wait()), so it is where the probe or switch stopped the axis.  Until
         * 2026-12-04 the chip's time of the question was given once the timer had run out: every
         * trigger came out as late as Klipper asked, a probe the deeper (the Creator 5's eddy
         * probe: PROBE_ACCURACY spread 0.006-0.011 mm, single probes to 0.048 mm too deep).
         */
        KS_SEND(k, KR_ENDSTOP_STATE, a[0], o->u.es.homing, (uint32_t)o->u.es.nextwake, ks_endstop_pin(k, o->u.es.pin));
    }
}

/* ---- analogue inputs ---- */

static void ks_adc_event(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;

    o->u.adc.value += k->hw.adc(k->hw.opaque, o->u.adc.pin);
    if (++o->u.adc.state < o->u.adc.sample_count) {
        ks_timer_set(k, tm, tm->t + o->u.adc.sample_ticks);
        return;
    }
    if (o->u.adc.value < o->u.adc.min || o->u.adc.value > o->u.adc.max) {
        if (++o->u.adc.invalid >= o->u.adc.range_count) {
            ks_shutdown(k, "ADC out of range");
            return;
        }
    } else {
        o->u.adc.invalid = 0;
    }
    o->u.adc.next_begin += o->u.adc.rest_ticks;
    if (o->u.adc.batched) {
        /* v0.14: each reading two bytes, little-endian, sent when the next would not fit in bytes_per_report */
        uint8_t *d = &o->u.adc.data[o->u.adc.data_count];

        d[0] = o->u.adc.value;
        d[1] = o->u.adc.value >> 8;
        o->u.adc.data_count += 2;
        if (o->u.adc.data_count + 2 > o->u.adc.bytes_per_report) {
            ks_send(k, KR_ANALOG_IN_VALUES, (const int64_t[]){ o->oid, (uint32_t)o->u.adc.next_begin, o->u.adc.data_count },
                    o->u.adc.data, o->u.adc.data_count);
            o->u.adc.data_count = 0;
        }
    } else {
        KS_SEND(k, KR_ANALOG_IN_STATE, o->oid, (uint32_t)o->u.adc.next_begin, o->u.adc.value);
    }
    o->u.adc.value = 0;
    o->u.adc.state = 0;
    ks_timer_set(k, tm, o->u.adc.next_begin);
}

static void ks_config_analog_in(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj_new(k, a[0], KO_ANALOG_IN);

    if (o) {
        o->tm.fn = ks_adc_event;
        o->u.adc.pin = a[1];
    }
}

static void ks_query_analog_in(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ANALOG_IN);
    uint64_t clock = ks_clock64(k, a[1]);

    if (!o) {
        return;
    }
    ks_timer_del(k, &o->tm);
    o->u.adc.sample_ticks = a[2];
    o->u.adc.sample_count = a[3];
    o->u.adc.rest_ticks = a[4];
    o->u.adc.min = a[5];
    o->u.adc.max = a[6];
    o->u.adc.range_count = a[7] ? a[7] : 1;
    o->u.adc.state = o->u.adc.invalid = 0;
    o->u.adc.value = 0;
    o->u.adc.batched = false;
    o->u.adc.data_count = 0;
    if (!o->u.adc.sample_count) {
        return;
    }
    if (!ks_too_close(k, clock)) {
        return;
    }
    o->u.adc.next_begin = clock < k->now ? k->now : clock;
    ks_timer_set(k, &o->tm, o->u.adc.next_begin);
}

/* Klipper v0.14's form: bytes_per_report, the readings then sent in batches (values=%*s) */
static void ks_query_analog_in_batched(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_ANALOG_IN);

    if (o && a[3] && a[5] > (int64_t)sizeof(o->u.adc.data)) {
        ks_shutdown(k, "Invalid analog_in bytes_per_report");
        return;
    }
    ks_query_analog_in(k, (const int64_t[]){ a[0], a[1], a[2], a[3], a[4], a[6], a[7], a[8] }, data, dlen);
    if (o) {
        o->u.adc.batched = true;
        o->u.adc.bytes_per_report = a[5];
    }
}

/* ---- the commands of Klipper itself that the engine has a model of ---- */

static const KsCmd ks_klipper_cmds[] = {
    { "identify offset=%u count=%c", ks_identify, KS_IN_SHUTDOWN },
    { "get_uptime", ks_get_uptime, KS_IN_SHUTDOWN },
    { "get_clock", ks_get_clock, KS_IN_SHUTDOWN },
    { "get_config", ks_get_config, KS_IN_SHUTDOWN },
    { "allocate_oids count=%c", ks_allocate_oids },
    { "finalize_config crc=%u", ks_finalize_config },
    { "clear_shutdown", ks_clear_shutdown, KS_IN_SHUTDOWN },
    { "emergency_stop", ks_emergency_stop, KS_IN_SHUTDOWN },
    { "reset", ks_reset, KS_IN_SHUTDOWN },
    { "debug_nop", ks_debug_nop, KS_IN_SHUTDOWN },
    { "debug_ping data=%*s", ks_debug_ping, KS_IN_SHUTDOWN },
    { "config_digital_out oid=%c pin=%u value=%c default_value=%c max_duration=%u", ks_config_digital_out },
    { "set_digital_out pin=%u value=%c", ks_set_digital_out },
    { "set_digital_out_pwm_cycle oid=%c cycle_ticks=%u", ks_set_pwm_cycle },
    { "queue_digital_out oid=%c clock=%u on_ticks=%u", ks_queue_digital_out },
    { "update_digital_out oid=%c value=%c", ks_update_digital_out },
    { "config_stepper oid=%c step_pin=%c dir_pin=%c invert_step=%c step_pulse_ticks=%u", ks_config_stepper },
    { "queue_step oid=%c interval=%u count=%hu add=%hi", ks_queue_step },
    { "set_next_step_dir oid=%c dir=%c", ks_set_next_step_dir },
    { "reset_step_clock oid=%c clock=%u", ks_reset_step_clock },
    { "stepper_get_position oid=%c", ks_stepper_get_position },
    { "stepper_stop_on_trigger oid=%c trsync_oid=%c", ks_stepper_stop_on_trigger },
    { "config_trsync oid=%c", ks_config_trsync },
    { "trsync_start oid=%c report_clock=%u report_ticks=%u expire_reason=%c", ks_trsync_start },
    { "trsync_set_timeout oid=%c clock=%u", ks_trsync_set_timeout },
    { "trsync_trigger oid=%c reason=%c", ks_trsync_trigger },
    { "config_endstop oid=%c pin=%c pull_up=%c", ks_config_endstop },
    { "endstop_home oid=%c clock=%u sample_ticks=%u sample_count=%c rest_ticks=%u pin_value=%c trsync_oid=%c trigger_reason=%c", ks_endstop_home },
    { "endstop_query_state oid=%c", ks_endstop_query_state },
    { "config_analog_in oid=%c pin=%u", ks_config_analog_in },
    { "query_analog_in oid=%c clock=%u sample_ticks=%u sample_count=%c rest_ticks=%u min_value=%hu max_value=%hu range_check_count=%c", ks_query_analog_in },
    { "query_analog_in oid=%c clock=%u sample_ticks=%u sample_count=%c rest_ticks=%u bytes_per_report=%c min_value=%hu max_value=%hu range_check_count=%c", ks_query_analog_in_batched },
    { NULL }
};

KSIM_REGISTER(klipper, ks_klipper_cmds, ks_klipper_rsps, NULL);

/* ---- the other families, and the list of them all ---- */

#include "klipper_sim_families.c.inc"

/* every registered response is given its slot; done once, whatever the number of chips */
static int ks_nrsp;

static void ks_register(void)
{
    int f, n = 0;

    if (ks_nrsp) {
        return;
    }
    for (f = 0; f < KS_NFAMILIES; f++) {
        KsRsp *const *r = ks_families[f]->responses;

        ks_families[f]->index = f;
        for (; r && *r; r++) {
            (*r)->slot = ++n;
        }
    }
    ks_nrsp = n;
}

/* the families' hooks, each family's in the list's order */
static void ks_families_shutdown(KSim *k)
{
    int f;

    for (f = 0; f < KS_NFAMILIES; f++) {
        if (ks_families[f]->shutdown) {
            ks_families[f]->shutdown(k);
        }
    }
}

static int ks_own_pin(KSim *k, int pin)
{
    int f, v;

    for (f = 0; f < KS_NFAMILIES; f++) {
        if (ks_families[f]->pin && (v = ks_families[f]->pin(k, pin)) >= 0) {
            return v;
        }
    }
    return -1;
}

/* (the families with a step hook, found once: it is called at every step of every stepper) */
static void ks_families_step(KSim *k, KsObj *o)
{
    static int8_t with[KS_FAMILIES_MAX + 1] = { -1 };
    int f, n = 0;

    if (with[0] == -1) {
        for (f = 0; f < KS_NFAMILIES; f++) {
            if (ks_families[f]->step) {
                with[n++] = f;
            }
        }
        with[n] = -2;
    }
    for (n = 0; with[n] >= 0; n++) {
        ks_families[with[n]]->step(k, o);
    }
}

static void ks_families_triggered(KSim *k, KsObj *es)
{
    int f;

    for (f = 0; f < KS_NFAMILIES; f++) {
        if (ks_families[f]->triggered) {
            ks_families[f]->triggered(k, es);
        }
    }
}

/* the watched pins whose level changed: each family that has the hook is told of each, at the clock it was told at */
static void ks_seen_event(KSim *k, KsTimer *tm)
{
    int f, w, b;

    for (w = 0; w < 4; w++) {
        while (k->seen[w] & k->watch[w]) {
            b = __builtin_ctzll(k->seen[w] & k->watch[w]);
            k->seen[w] &= ~(1ull << b);
            for (f = 0; f < KS_NFAMILIES; f++) {
                if (ks_families[f]->seen) {
                    ks_families[f]->seen(k, w * 64 + b);
                }
            }
        }
        k->seen[w] = 0;
    }
}

static void ks_families_homing(KSim *k, bool on)
{
    int f;

    for (f = 0; f < KS_NFAMILIES; f++) {
        if (ks_families[f]->homing) {
            ks_families[f]->homing(k, on);
        }
    }
}

#if defined(KLIPPER_SIM_TEST) || defined(KLIPPER_SIM_REPLAY) || defined(KLIPPER_SIM_INSPECT)
/* for the tests: the n-th registered command and response (from 0), the families' one after another; NULL past the last */
static const KsCmd *ks_cmd_at(int n)
{
    int f;

    for (f = 0; f < KS_NFAMILIES; f++) {
        const KsCmd *c = ks_families[f]->commands;

        for (; c && c->format; c++) {
            if (n-- == 0) {
                return c;
            }
        }
    }
    return NULL;
}

static const KsRsp *ks_rsp_at(int n)
{
    int f;

    for (f = 0; f < KS_NFAMILIES; f++) {
        KsRsp *const *r = ks_families[f]->responses;

        for (; r && *r; r++) {
            if (n-- == 0) {
                return *r;
            }
        }
    }
    return NULL;
}
#endif


/* ---- the dictionary ---- */

/*
 * The firmware's dictionary is JSON; this reads as much of JSON as that takes and hands every
 * value that is not itself an object to `leaf`, with the keys that lead to it (at most four deep;
 * a list's items come with the list's key, numbered by `index`).
 */
typedef struct KsJson {
    const char *p, *end;
    char key[4][KS_JSON_TEXT];
    void (*leaf)(void *ctx, int depth, char key[4][KS_JSON_TEXT], int index, const char *text, bool is_string);
    void *ctx;
    bool bad;
} KsJson;

static void ks_json_space(KsJson *j)
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\n' || *j->p == '\r' || *j->p == '\t')) {
        j->p++;
    }
}

/* a string, its escapes undone as far as a dictionary has any; false at a malformed one */
static bool ks_json_string(KsJson *j, char *out, size_t size)
{
    size_t n = 0;

    if (j->p >= j->end || *j->p != '"') {
        return false;
    }
    for (j->p++; j->p < j->end && *j->p != '"'; j->p++) {
        char c = *j->p;

        if (c == '\\' && j->p + 1 < j->end) {
            c = *++j->p;
            c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
            if (c == 'u' && j->p + 4 < j->end) {
                char hex[5] = { j->p[1], j->p[2], j->p[3], j->p[4], 0 };

                c = (char)strtol(hex, NULL, 16);
                j->p += 4;
            }
        }
        if (n + 1 < size) {
            out[n++] = c;
        }
    }
    out[n] = 0;
    if (j->p >= j->end) {
        return false;
    }
    j->p++;
    return true;
}

static void ks_json_value(KsJson *j, int depth, int index)
{
    char text[KS_JSON_TEXT];

    ks_json_space(j);
    if (j->p >= j->end || j->bad) {
        j->bad = true;
        return;
    }
    if (*j->p == '{') {
        j->p++;
        for (;;) {
            char key[KS_JSON_TEXT];

            ks_json_space(j);
            if (j->p < j->end && *j->p == '}') {
                j->p++;
                return;
            }
            if (!ks_json_string(j, key, sizeof(key))) {
                j->bad = true;
                return;
            }
            ks_json_space(j);
            if (j->p >= j->end || *j->p++ != ':') {
                j->bad = true;
                return;
            }
            if (depth < 4) {
                memcpy(j->key[depth], key, sizeof(key));
            }
            ks_json_value(j, depth + 1, -1);
            ks_json_space(j);
            if (j->bad || j->p >= j->end) {
                j->bad = true;
                return;
            }
            if (*j->p == ',') {
                j->p++;
            }
        }
    }
    if (*j->p == '[') {
        int i = 0;

        j->p++;
        for (;;) {
            ks_json_space(j);
            if (j->p < j->end && *j->p == ']') {
                j->p++;
                return;
            }
            ks_json_value(j, depth, i++);
            ks_json_space(j);
            if (j->bad || j->p >= j->end) {
                j->bad = true;
                return;
            }
            if (*j->p == ',') {
                j->p++;
            }
        }
    }
    if (*j->p == '"') {
        if (!ks_json_string(j, text, sizeof(text))) {
            j->bad = true;
            return;
        }
        if (depth <= 4) {
            j->leaf(j->ctx, depth, j->key, index, text, true);
        }
        return;
    }
    {
        size_t n = 0;

        while (j->p < j->end && !strchr(",}] \n\r\t", *j->p)) {
            if (n + 1 < sizeof(text)) {
                text[n++] = *j->p;
            }
            j->p++;
        }
        text[n] = 0;
        if (!n) {
            j->bad = true;
            return;
        }
        if (depth <= 4) {
            j->leaf(j->ctx, depth, j->key, index, text, false);
        }
    }
}

/* the arguments of a message's format "name a=%c b=%u ...": their names (to `names`, each KS_NAME long) and kinds; how many */
static int ks_format_args(const char *f, char names[KS_ARGS][KS_NAME], char *type)
{
    const char *p = strchr(f, ' ');
    int n = 0;

    while (p && n < KS_ARGS) {
        const char *eq, *end;
        size_t len;

        p++;
        eq = strchr(p, '=');
        end = strchr(p, ' ');
        if (!eq || (end && end < eq)) {
            p = end;
            continue;
        }
        len = eq - p < KS_NAME - 1 ? eq - p : KS_NAME - 1;
        memcpy(names[n], p, len);
        names[n][len] = 0;
        type[n] = memchr(eq, 's', end ? (size_t)(end - eq) : strlen(eq)) ? 's' : 'v';
        n++;
        p = end;
    }
    return n;
}

/* which of `n` names is `name`; -1: none */
static int ks_name_index(char names[KS_ARGS][KS_NAME], int n, const char *name)
{
    int i;

    for (i = 0; i < n; i++) {
        if (!strcmp(names[i], name)) {
            return i;
        }
    }
    return -1;
}

/* is `format`'s name (up to its first space) this one of `len` characters? */
static bool ks_format_named(const char *format, const char *name, size_t len)
{
    return strcspn(format, " ") == len && !strncmp(format, name, len);
}

static void ks_stub_run(KSim *k, const int64_t *a, const uint8_t *data, int dlen);

#include "klipper_sim_stubs.c.inc"

/* the command's slot filled from its format; false: no family has a model of it as this firmware has it, and no stub is given for it */
static bool ks_cmd_bind(KsCmdSlot *slot, const char *format, KsStubs *stubs)
{
    char names[KS_ARGS][KS_NAME], own[KS_ARGS][KS_NAME], type[KS_ARGS];
    size_t len = strcspn(format, " ");
    int f, i;

    memset(slot, 0, sizeof(*slot));
    slot->known = 1;
    snprintf(slot->name, sizeof(slot->name), "%.*s", (int)len, format);
    slot->nargs = ks_format_args(format, names, slot->type);
    /* (a command may be registered more than once, one form an entry: Kalico's query_adxl345 has no clock) */
    for (f = 0; f < KS_NFAMILIES; f++) {
        const KsCmd *c = ks_families[f]->commands;

        for (; c && c->format; c++) {
            int nown;

            if (!ks_format_named(c->format, format, len)) {
                continue;
            }
            nown = ks_format_args(c->format, own, type);
            if (nown != slot->nargs) {
                continue;
            }
            for (i = 0; i < slot->nargs; i++) {
                slot->to[i] = ks_name_index(own, nown, names[i]);
                if (slot->to[i] < 0) {
                    break;
                }
            }
            if (i < slot->nargs) {
                continue;
            }
            slot->fn = c->fn;
            slot->flags = c->flags;
            return true;
        }
    }
    return ks_stub_bind(stubs, slot, names);
}

static void ks_dict_leaf(void *ctx, int depth, char key[4][KS_JSON_TEXT], int index, const char *text, bool is_string)
{
    KSim *k = ctx;
    int f;

    for (f = 0; f < KS_NFAMILIES; f++) {
        if (ks_families[f]->dict) {
            ks_families[f]->dict(k, depth, key, index, text, is_string);
        }
    }
    if (depth == 2 && !strcmp(key[0], "commands") && !is_string) {
        int id = atoi(text);

        if (KS_ID(id) >= 0 && KS_ID(id) < KS_IDS) {
            ks_cmd_bind(&k->cmd[KS_ID(id)], key[1], k->stubs);
        }
    } else if (depth == 2 && (!strcmp(key[0], "responses") || !strcmp(key[0], "output")) && !is_string) {
        int id = atoi(text), j;
        size_t len = strcspn(key[1], " ");

        if (!strcmp(key[0], "output")) {
            if (!strcmp(key[1], "Timer too close") || !strcmp(key[1], "Timer too close waketime = %u,timer_read_time = %u")) {
                k->too_close_prints = true;
                k->too_close_id = id;
                k->too_close_args = key[1][15] != 0;
            } else if (!strcmp(key[1], "Timer too close count=%u")) {
                k->too_close_counts = true;
                k->too_close_id = id;
            }
            return;
        }
        ks_stubs_response(k->stubs, key[1], id);
        for (f = 0; f < KS_NFAMILIES; f++) {
            KsRsp *const *w = ks_families[f]->responses;

            for (; w && *w; w++) {
                if (ks_format_named((*w)->format, key[1], len)) {
                    KsRspSlot *r = &k->rsp[KS_SLOT(*w)];
                    char names[KS_ARGS][KS_NAME], own[KS_ARGS][KS_NAME], type[KS_ARGS];
                    int nown = ks_format_args((*w)->format, own, type);

                    /* (a firmware with two forms of one response, the stand-alone test's: each is bound to its own form) */
                    if (r->have && r->exact && strcmp((*w)->format, key[1])) {
                        continue;
                    }
                    r->exact = !strcmp((*w)->format, key[1]);
                    r->id = id;
                    r->nargs = ks_format_args(key[1], names, r->type);
                    r->have = true;
                    for (j = 0; j < r->nargs; j++) {
                        r->from[j] = ks_name_index(own, nown, names[j]);
                    }
                }
            }
        }
    } else if (depth == 2 && !strcmp(key[0], "config") && strcmp(key[1], "INITIAL_PINS")) {
        if (!strcmp(key[1], "CLOCK_FREQ")) {
            k->freq = atof(text);
        } else if (!strcmp(key[1], "ADC_MAX")) {
            k->adc_max = atoi(text);
        } else if (!strcmp(key[1], "PWM_MAX")) {
            k->pwm_max = atoi(text);
        } else if (!strcmp(key[1], "MCU")) {
            snprintf(k->mcu, sizeof(k->mcu), "%s", text);
        } else if (!strcmp(key[1], "STEPPER_BOTH_EDGE") || !strcmp(key[1], "STEPPER_STEP_BOTH_EDGE")) {
            /* (the older name, Creality's; the newer, Kalico's and today's Klipper's - without it a
               step would be a whole pulse: two microsteps on a driver set to step on both edges) */
            k->both_edge = atoi(text) != 0;
        }
    } else if (depth == 2 && !strcmp(key[0], "config") && !strcmp(key[1], "INITIAL_PINS")) {
        snprintf(k->initial_pins, sizeof(k->initial_pins), "%s", text);
    } else if (depth == 3 && !strcmp(key[0], "enumerations") && !strcmp(key[1], "pin") && !is_string) {
        if (index <= 0 && k->npins < 48) {
            snprintf(k->pins[k->npins].name, sizeof(k->pins[0].name), "%s", key[2]);
            k->pins[k->npins].start = atoi(text);
            k->pins[k->npins].count = 1;
            k->npins++;
        } else if (index == 1 && k->npins) {
            k->pins[k->npins - 1].count = atoi(text);
        }
    } else if (depth == 3 && !strcmp(key[0], "enumerations") && !strcmp(key[1], "static_string_id") && !is_string) {
        k->str = realloc(k->str, (k->nstr + 1) * sizeof(*k->str));
        k->str[k->nstr].text = strdup(key[2]);
        k->str[k->nstr].id = atoi(text);
        k->nstr++;
    }
}

typedef struct KsAugment {
    char (*name)[KS_NAME];              /* the commands without a model */
    int max_id, n;
    KsStubs *stubs;
} KsAugment;

static void ks_augment_leaf(void *ctx, int depth, char key[4][KS_JSON_TEXT], int index, const char *text, bool is_string)
{
    KsAugment *g = ctx;

    if (depth == 3 && !strcmp(key[0], "enumerations") && !strcmp(key[1], "static_string_id") && !is_string) {
        if (atoi(text) > g->max_id) {
            g->max_id = atoi(text);
        }
    } else if (depth == 2 && !strcmp(key[0], "commands") && !is_string) {
        KsCmdSlot slot;

        if (!ks_cmd_bind(&slot, key[1], g->stubs)) {
            g->name = realloc(g->name, (g->n + 1) * sizeof(*g->name));
            memcpy(g->name[g->n++], slot.name, KS_NAME);
        }
    }
}

/*
 * The dictionary with a static string added for every command the engine has no model of
 * ("<command>: no model in the simulated chip - set chip.<name>=emulated"), numbered after
 * the firmware's own: the reason the chip gives when such a command comes, readable in
 * Klipper's log and on the printer's screen.  NULL: nothing to add (every command has a
 * model), or no list of static strings to add to.  The caller frees it.  `stubs`: the stubs
 * file given with the dictionary (NULL: none) - its commands have a model.
 */
static char *ks_dict_augment_with(const char *json, size_t len, const char *chip, int *added, KsStubs *stubs)
{
    KsAugment g = { .stubs = stubs };
    KsJson j = { .p = json, .end = json + len, .leaf = ks_augment_leaf, .ctx = &g };
    const char *at;
    char *out, *add;
    size_t head, add_len = 0;
    int i;

    ks_json_value(&j, 0, -1);
    *added = 0;
    /* the list itself: the name as a key with an object for its value (the words also stand in messages' formats) */
    for (at = strstr(json, "\"static_string_id\""); at; at = strstr(at + 1, "\"static_string_id\"")) {
        const char *p = at + strlen("\"static_string_id\"");

        p += strspn(p, " \t\r\n");
        if (*p == ':' && p[1 + strspn(p + 1, " \t\r\n")] == '{') {
            at = strchr(p, '{');
            break;
        }
    }
    if (j.bad || !g.n || !at) {
        free(g.name);
        return NULL;
    }
    add = malloc((size_t)g.n * 256);
    for (i = 0; i < g.n; i++) {
        char why[160];

        ks_no_model_text(why, sizeof(why), g.name[i], chip);
        add_len += snprintf(add + add_len, 256, "\"%s\":%d,", why, g.max_id + 1 + i);
    }
    head = at + 1 - json;
    out = malloc(len + add_len + 1);
    memcpy(out, json, head);
    memcpy(out + head, add, add_len);
    memcpy(out + head + add_len, json + head, len - head);
    out[len + add_len] = 0;
    free(add);
    free(g.name);
    *added = g.n;
    return out;
}

#if defined(KLIPPER_SIM_TEST) || defined(KLIPPER_SIM_REPLAY) || defined(KLIPPER_SIM_INSPECT)
/* (the tests' and the replay's: no stubs file) */
static char *ks_dict_augment(const char *json, size_t len, const char *chip, int *added)
{
    return ks_dict_augment_with(json, len, chip, added, NULL);
}
#endif

/* ---- the engine as a whole ---- */

static void ks_clear(KSim *k)
{
    int i;

    for (i = 0; i < k->noid; i++) {
        if (k->oid[i]) {
            ks_obj_free(k->oid[i]);
        }
    }
    free(k->oid);
    k->oid = NULL;
    k->noid = 0;
    k->nheap = 0;
    k->stats_tm.at = 0;
    k->late_tm.at = 0;
    k->late_count = 0;
    k->late_said = 0;
    k->seen_tm.at = 0;
    memset(k->watch, 0, sizeof(k->watch));
    memset(k->seen, 0, sizeof(k->seen));
    k->shutdown = k->configured = k->restarting = k->hung = false;
    k->crc = 0;
    k->moves = 0;
    k->move_count = 0;
    k->step_taken = k->step_given = k->move_epoch = k->move_peak = k->move_said = k->move_seq = 0;
    k->rx_len = 0;
    k->held = false;
    k->seq = 0;
    k->error[0] = 0;
}

/*
 * A chip of this dictionary (JSON text; not kept).  `blob` is what identify gives out: the
 * dictionary compressed as the firmware has it (kept by the caller for the chip's life).
 * move_count: the firmware's own number of places in its move queue.  `stubs`: the stubs file
 * given with the dictionary (NULL: none; the caller's, kept for the chip's life).  NULL: not a
 * dictionary.
 */
static KSim *ksim_new_with(const KsHw *hw, const char *chip, const char *json, size_t len, const uint8_t *blob, uint32_t blob_len, int move_count,
                           KsStubs *stubs)
{
    KSim *k = calloc(1, sizeof(*k));
    KsJson j = { .p = json, .end = json + len, .leaf = ks_dict_leaf, .ctx = k };
    int f;

    ks_register();
    k->stubs = stubs;
    k->rsp = calloc(ks_nrsp, sizeof(*k->rsp));
    for (f = 0; f < KS_NFAMILIES; f++) {
        if (ks_families[f]->state_size) {
            k->state[f] = calloc(1, ks_families[f]->state_size);
        }
    }
    k->hw = *hw;
    snprintf(k->chip, sizeof(k->chip), "%s", chip);
    k->blob = blob;
    k->blob_len = blob_len;
    k->move_count_fw = move_count;
    k->adc_max = 4095;
    ks_json_value(&j, 0, -1);
    if (j.bad || k->freq <= 0 || !ks_have(k, KR_IDENTIFY)) {
        for (f = 0; f < KS_NFAMILIES; f++) {
            free(k->state[f]);
        }
        free(k->rsp);
        free(k);
        return NULL;
    }
    k->stats_tm.fn = ks_stats_event;
    k->late_tm.fn = ks_late_event;
    k->seen_tm.fn = ks_seen_event;
    for (f = 0; f < KS_NFAMILIES; f++) {
        if (ks_families[f]->init) {
            ks_families[f]->init(k);
        }
    }
    return k;
}

/*
 * The chip is no more (another dictionary takes its place: a new program was flashed).  Its
 * oids, its timers, what it read out of the dictionary and every family's state are freed; the
 * caller's own - identify's data and the stubs file - are the caller's to free, after this.
 */
static void ksim_free(KSim *k)
{
    int f, i;

    if (!k) {
        return;
    }
    ks_clear(k);
    for (f = 0; f < KS_NFAMILIES; f++) {
        if (ks_families[f]->free) {
            ks_families[f]->free(k);
        }
        free(k->state[f]);
    }
    for (i = 0; i < k->nstr; i++) {
        free(k->str[i].text);
    }
    free(k->str);
    free(k->heap);
    free(k->rsp);
    free(k);
}

#if defined(KLIPPER_SIM_TEST) || defined(KLIPPER_SIM_REPLAY) || defined(KLIPPER_SIM_INSPECT)
static KSim *ksim_new(const KsHw *hw, const char *chip, const char *json, size_t len, const uint8_t *blob, uint32_t blob_len, int move_count)
{
    return ksim_new_with(hw, chip, json, len, blob, blob_len, move_count, NULL);
}
#endif

static void ksim_wake(KSim *k)
{
    k->hw.wake_at(k->hw.opaque, k->nheap && !k->hung ? k->heap[0]->t : UINT64_MAX);
}

/* the chip starts (again): its clock is `now` (0 at its power-on), nothing is configured, and it says "starting" */
static void ksim_restart(KSim *k, uint64_t now)
{
    int f;

    ks_clear(k);
    k->now = k->arrived = now;
    {
        /* the pins the firmware sets as it starts: "PC7,!PB0" - high, or low after a "!" */
        const char *p = k->initial_pins;

        while (*p) {
            size_t l = strcspn(p, ",");
            bool low = *p == '!';
            int pin = ks_pin_number(k, p + low, l - low);

            if (pin >= 0) {
                ks_pin_out(k, pin, !low);
            }
            p += l;
            p += *p == ',';
        }
    }
    if (ks_have(k, KR_STARTING)) {
        KS_SEND(k, KR_STARTING, 0);
    }
    if (ks_have(k, KR_STATS)) {
        ks_timer_set(k, &k->stats_tm, now + ks_us(k, 5e6));
    }
    for (f = 0; f < KS_NFAMILIES; f++) {
        if (ks_families[f]->start) {
            ks_families[f]->start(k);
        }
    }
    ksim_wake(k);
}

/* run what is due by the chip's clock `now` */
static void ksim_run(KSim *k, uint64_t now)
{
    bool was = k->running;

    k->running = true;
    while (k->nheap && k->heap[0]->t <= now && !k->restarting && !k->hung) {
        KsTimer *tm = k->heap[0];

        ks_timer_del(k, tm);
        if (tm->t > k->now) {
            k->now = tm->t;
        }
        tm->fn(k, tm);
    }
    if (now > k->now) {
        k->now = now;
    }
    k->running = was;
    ksim_wake(k);
}

/*
 * The board moved one of the chip's pins, and the level the chip sees there changed, at the chip's clock `now`.  A pin
 * a family watches (ks_pin_watch()) is looked at by its hook then - as a firmware's interrupt on the pin's edge would
 * run at once - after all that was due before.  (While the engine is running - a pin it drove moved another - the look
 * waits for its timer, at that same clock.)
 */
static void ksim_pin_seen(KSim *k, int pin, uint64_t now)
{
    uint64_t bit = 1ull << (pin & 63);

    if (pin < 0 || pin > 255 || !(k->watch[pin >> 6] & bit)) {
        return;
    }
    k->seen[pin >> 6] |= bit;
    if (!k->seen_tm.at || k->seen_tm.t > MAX(now, k->now)) {
        ks_timer_set(k, &k->seen_tm, MAX(now, k->now));
    }
    if (!k->running) {
        ksim_run(k, now);
    }
}

static void ks_message(KSim *k, const uint8_t *m, int len, int *i)
{
    int64_t id, v, a[KS_ARGS] = { 0 };
    const uint8_t *data = NULL;
    const KsCmdSlot *c;
    int dlen = 0, n;

    if (!ks_get_vlq(m, len, i, &id) || KS_ID(id) < 0 || KS_ID(id) >= KS_IDS || !k->cmd[KS_ID(id)].known) {
        ks_shutdown(k, "Invalid command");
        *i = len;
        return;
    }
    c = &k->cmd[KS_ID(id)];
    for (n = 0; n < c->nargs; n++) {
        if (c->type[n] == 's') {
            if (*i >= len || *i + 1 + m[*i] > len) {
                ks_shutdown(k, "Command parser error");
                *i = len;
                return;
            }
            dlen = m[*i];
            data = m + *i + 1;
            *i += 1 + dlen;
            v = dlen;
            if (c->to[n] >= 0) {
                k->arg_bytes[c->to[n]] = data;
            }
        } else if (!ks_get_vlq(m, len, i, &v)) {
            ks_shutdown(k, "Command parser error");
            *i = len;
            return;
        }
        if (c->to[n] >= 0) {
            a[c->to[n]] = v;
        }
    }
    k->commands++;
    if (!c->fn) {
        if (!k->shutdown) {
            ks_no_model(k, c->name);
        } else {
            KS_SEND(k, KR_IS_SHUTDOWN, k->shutdown_id);
        }
        return;
    }
    if (k->shutdown && !(c->flags & KS_IN_SHUTDOWN)) {
        KS_SEND(k, KR_IS_SHUTDOWN, k->shutdown_id);
        return;
    }
    k->doing = c->name;
    k->cur = c;
    c->fn(k, a, data, dlen);
}

/* the blocks that have come are run, one after another, until one's command holds the line (ks_release()) */
static void ks_pump(KSim *k)
{
    while (k->rx_len && !k->held && !k->restarting) {
        int blen = k->rx[0], at = 2;
        uint16_t crc;

        if (blen < 5 || blen > KS_BLOCK_MAX) {
            /* not a block's start: on to the byte after the next end mark */
            uint8_t *e = memchr(k->rx, 0x7e, k->rx_len);
            int drop = e ? e + 1 - k->rx : k->rx_len;

            memmove(k->rx, k->rx + drop, k->rx_len - drop);
            k->rx_len -= drop;
            if (e) {
                ks_send_block(k, NULL, 0);              /* "this is where I am": the sender sends again */
            }
            continue;
        }
        if (k->rx_len < blen) {
            break;
        }
        crc = ks_crc16(k->rx, blen - 3);
        if (k->rx[blen - 1] != 0x7e || k->rx[blen - 3] != crc >> 8 || k->rx[blen - 2] != (crc & 0xff) || (k->rx[1] & 0xf0) != 0x10) {
            k->rx[0] = 0;                               /* dropped as above */
            continue;
        }
        if ((k->rx[1] & 0xf) == (k->seq & 0xf)) {
            k->seq = (k->seq + 1) & 0xf;
            while (at < blen - 3 && !k->restarting) {
                ks_message(k, k->rx, blen - 3, &at);
            }
        }
        if (k->restarting) {
            return;                                     /* the chip is gone: ksim_restart() comes */
        }
        memmove(k->rx, k->rx + blen, k->rx_len - blen);
        k->rx_len -= blen;
        if (!k->held) {
            ks_send_block(k, NULL, 0);
        }
    }
}

/*
 * A command the firmware does not come back from until it is done (Creality's probe averaging
 * its gauges): the block it came in is acknowledged only then, and what came after it waits -
 * which is what keeps Klipper from asking again while the answer is still being made.
 */
static void ks_hold(KSim *k)
{
    k->held = true;
}

static void ks_release(KSim *k)
{
    if (k->held) {
        k->held = false;
        ks_send_block(k, NULL, 0);
        k->arrived = k->now;
        ks_pump(k);
    }
}

/* bytes from the printer's computer, come at the chip's clock `now` */
static void ksim_rx(KSim *k, const uint8_t *buf, int len, uint64_t now)
{
    bool was = k->running;

    ksim_run(k, now);
    k->running = true;
    if (!k->held) {
        k->arrived = now;
    }
    if (k->hung) {
        len = 0;                        /* (a program stuck in an interrupt reads nothing from its line) */
    }
    if (len > (int)sizeof(k->rx) - k->rx_len) {
        len = sizeof(k->rx) - k->rx_len;
    }
    memcpy(k->rx + k->rx_len, buf, len);
    k->rx_len += len;
    ks_pump(k);
    k->running = was;
    if (!k->running && k->seen_tm.at && k->seen_tm.t <= k->now) {
        ksim_run(k, k->now);            /* a watched pin moved by what a command drove: looked at now */
    }
    ksim_wake(k);
}

#ifdef KLIPPER_SIM_TEST
#include "klipper_sim_test.c.inc"
#endif
#ifdef KLIPPER_SIM_REPLAY
#include "klipper_sim_replay.c.inc"
#endif
