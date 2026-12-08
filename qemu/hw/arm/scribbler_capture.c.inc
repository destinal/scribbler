/*
 * ---- the logic analyzer's capture (`scribbler capture`, the "capture" property) ----
 * printer_boards.c includes this.  Off by default: until a capture starts nothing is recorded
 * and each hook below is one test of `cap_on`, a static flag that stays false.
 *
 * What a capture records, in this chip's emulator, each at its time on the printer's shared
 * clock (clock_shared_now(); a simulated chip's pins and bytes at the engine's own clock for
 * them, k->now, not at the 50 us later the engine was woken):
 *   - the chip's output pins as it drives them (board_pin_out(): every chip family's port code
 *     and the simulated engine end there), selected by a mask of pins;
 *   - its input pins as the printer drives them (pin_set()), likewise;
 *   - Klipper's line, both ways, as bytes (board_line_bytes(): UART, USB and CAN payloads);
 *   - the stepper drivers' datagrams and their answers (driver_datagram(), driver_reply());
 *   - the converter's readings, when the firmware reads one (board_adc_read());
 *   - marks the host puts in ("mark TEXT").
 *
 * Into memory in chunks of CAP_CHUNK bytes; a thread of its own writes the full ones to
 * DIR/NAME.evt.  When the disk cannot keep up and the memory (mem=, default 64 MB) is full,
 * the chip waits for the writer: nothing is lost, the printer's time runs slower (the time
 * waited is counted: "waited_ns").  In ring mode (ring=NS) nothing is written: the chunks older
 * than NS are reused, and "save" writes what is held and ends the capture.
 *
 * The file: chunks, each "SCK1", its length (u32, little-endian), the shared time of its first
 * event (i64 LE, ns), then records: the time since the record before (the first: since the
 * chunk's time; zigzag varint, ns - a simulated chip's edge may be a little earlier than the
 * byte before it), a tag byte (CAP_K_*), then by tag:
 *   OUT, IN:  pin (varint, port * 16 + number), level (byte: 0, 1, 2 = not driven)
 *   LINE:     direction (byte: 0 to the chip, 1 from it), count (varint), the bytes
 *   TMC:      driver (varint), direction (byte: 0 the chip's datagram, 1 the driver's answer), count (varint), bytes
 *   ADC:      channel (varint), value (varint)
 *   MARK:     count (varint), text
 *   START:    pin (varint), level (byte: 0, 1) - each selected pin's level as the capture begins
 * Beside it DIR/NAME.json says what was asked and how it went (written at the start and the end).
 * host/core/src/capture.rs reads both.
 *
 * This part records; scribbler_capture_ctl.c.inc (included where BoardState is known) starts,
 * ends and reports a capture (the "capture" property).
 */
#ifdef PRINTER_BOARDS_TEST     /* (printer_boards.c's stand-alone test has no QEMU: nothing is recorded) */
#define CAP_KLIPPER_SHUTDOWN()      do { } while (0)
#else
#define CAP_CHUNK           (1 << 20)
#define CAP_MEM_DEFAULT     (64 << 20)
#define CAP_K_OUT           1
#define CAP_K_IN            2
#define CAP_K_LINE          3
#define CAP_K_TMC           4
#define CAP_K_ADC           5
#define CAP_K_MARK          6
#define CAP_K_START         7           /* a pin's level when the capture began */
#define CAP_G_LINE          1           /* groups: Klipper's line */
#define CAP_G_TMC           2           /* ... the drivers' datagrams */
#define CAP_G_ADC           4           /* ... the converter's readings */
#define CAP_NPIN            256

typedef struct CapChunk {
    struct CapChunk *next;
    int64_t base, last;                 /* the shared time of its first and last event */
    uint32_t len;
    uint8_t data[CAP_CHUNK];
} CapChunk;

typedef struct Capture {
    char *dir, *name;
    FILE *f;
    uint32_t pins_out[CAP_NPIN / 32], pins_in[CAP_NPIN / 32];
    uint32_t groups;
    uint8_t level_out[CAP_NPIN], level_in[CAP_NPIN];    /* the last level recorded (0xff: none yet) */
    int64_t ring_ns;                    /* ring mode: the time kept; 0 streams to the file */
    size_t max_chunks, nchunks;
    bool sim;
    CapChunk *cur;                      /* being filled (the emulator's thread) */
    int64_t prev;                       /* the time of the last record */
    /* shared with the writer thread, under `lock` */
    QemuMutex lock;
    QemuCond cond;
    CapChunk *full, *full_tail, *free;  /* to be written (oldest first); free to fill */
    bool writing, quit;
    QemuThread thread;
    uint64_t written;                   /* bytes in the file */
    int write_errno;
    /* counts */
    uint64_t events, bytes, chunks_reused;
    int64_t waited_ns, t0, t_end;
    int64_t started_rt;
    /* ring mode's trigger in the emulator: Klipper's shutdown as the chip says it on its line (KWatch) */
    bool on_shutdown;
    int64_t post_ns;                    /* ... the time recorded after it before the ring is saved */
    QEMUTimer *trigger_timer;
    char saved_by[96];
} Capture;

static bool cap_on;                     /* a capture records: the hooks' one test */
static Capture *cap_now;
static int64_t cap_sim_at;              /* a simulated chip's edge: its own time (QEMU_CLOCK_VIRTUAL ns); 0: now */

static int64_t clock_shared_now(void);

static void cap_le32(uint8_t *p, uint32_t v)
{
    p[0] = v;
    p[1] = v >> 8;
    p[2] = v >> 16;
    p[3] = v >> 24;
}

static void *cap_writer(void *opaque)
{
    Capture *c = opaque;

    qemu_mutex_lock(&c->lock);
    for (;;) {
        CapChunk *k;
        uint8_t head[16];

        while (!c->full && !c->quit) {
            qemu_cond_wait(&c->cond, &c->lock);
        }
        if (!c->full) {
            break;
        }
        k = c->full;
        c->full = k->next;
        if (!c->full) {
            c->full_tail = NULL;
        }
        qemu_mutex_unlock(&c->lock);
        memcpy(head, "SCK1", 4);
        cap_le32(head + 4, k->len);
        cap_le32(head + 8, (uint32_t)k->base);
        cap_le32(head + 12, (uint32_t)((uint64_t)k->base >> 32));
        if (fwrite(head, 1, 16, c->f) != 16 || fwrite(k->data, 1, k->len, c->f) != k->len) {
            c->write_errno = errno ? errno : EIO;
        }
        qemu_mutex_lock(&c->lock);
        c->written += 16 + k->len;
        k->next = c->free;
        c->free = k;
        qemu_cond_broadcast(&c->cond);
    }
    qemu_mutex_unlock(&c->lock);
    fflush(c->f);
    return NULL;
}

/* the filled chunk joins those to be written (or, in ring mode, kept) */
static void cap_push(Capture *c, CapChunk *k)
{
    k->next = NULL;
    qemu_mutex_lock(&c->lock);
    if (c->full_tail) {
        c->full_tail->next = k;
    } else {
        c->full = k;
    }
    c->full_tail = k;
    qemu_cond_broadcast(&c->cond);
    qemu_mutex_unlock(&c->lock);
}

/* a chunk to fill: a free one, a new one while the memory allows, in ring mode the oldest; else wait for the writer */
static CapChunk *cap_take(Capture *c, int64_t now)
{
    CapChunk *k = NULL;

    qemu_mutex_lock(&c->lock);
    if (c->ring_ns) {
        /* chunks wholly older than the ring's length are free again (the newest is always kept) */
        while (c->full && c->full != c->full_tail && c->full->last < now - c->ring_ns) {
            CapChunk *old = c->full;

            c->full = old->next;
            old->next = c->free;
            c->free = old;
            c->chunks_reused++;
        }
    }
    if (c->free) {
        k = c->free;
        c->free = k->next;
    } else if (c->nchunks < c->max_chunks) {
        c->nchunks++;
        qemu_mutex_unlock(&c->lock);
        k = g_try_malloc(sizeof(CapChunk));
        qemu_mutex_lock(&c->lock);
        if (!k) {
            c->nchunks--;
        }
    }
    if (!k && c->ring_ns && c->full) {
        k = c->full;
        c->full = k->next;
        if (!c->full) {
            c->full_tail = NULL;
        }
        c->chunks_reused++;
    }
    if (!k) {
        int64_t t = get_clock();

        while (!c->free) {
            qemu_cond_wait(&c->cond, &c->lock);
        }
        k = c->free;
        c->free = k->next;
        c->waited_ns += get_clock() - t;
    }
    qemu_mutex_unlock(&c->lock);
    k->len = 0;
    k->next = NULL;
    return k;
}

static uint8_t *cap_put_varint(uint8_t *p, uint64_t v)
{
    while (v >= 0x80) {
        *p++ = (v & 0x7f) | 0x80;
        v >>= 7;
    }
    *p++ = v;
    return p;
}

/* room for `need` bytes of a record at `now`: the record's start, its time written */
static uint8_t *cap_begin(Capture *c, int64_t now, size_t need)
{
    CapChunk *k = c->cur;
    int64_t dt;

    if (k && k->len + need + 10 > CAP_CHUNK) {
        cap_push(c, k);
        k = c->cur = NULL;
    }
    if (!k) {
        k = c->cur = cap_take(c, now);
        k->base = k->last = c->prev = now;
    }
    dt = now - c->prev;
    c->prev = now;
    k->last = MAX(k->last, now);
    c->events++;
    return cap_put_varint(k->data + k->len, ((uint64_t)dt << 1) ^ (uint64_t)(dt >> 63));     /* (zigzag) */
}

static void cap_end(Capture *c, uint8_t *p)
{
    uint32_t n = p - c->cur->data;

    c->bytes += n - c->cur->len;
    c->cur->len = n;
}

static int64_t cap_time(void)
{
    int64_t now = clock_shared_now();

    return cap_sim_at ? now + (cap_sim_at - qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL)) : now;
}

/* a pin's level changed (out: the chip drove it; in: the printer did), -1: let go */
static void cap_pin(int kind, int pin, int level)
{
    Capture *c = cap_now;
    uint8_t *last = kind == CAP_K_IN ? c->level_in : c->level_out, v = level < 0 ? 2 : level > 0;
    const uint32_t *mask = kind == CAP_K_IN ? c->pins_in : c->pins_out;
    uint8_t *p;

    if (pin < 0 || pin >= CAP_NPIN || !(mask[pin / 32] >> (pin % 32) & 1) || last[pin] == v) {
        return;
    }
    last[pin] = v;
    p = cap_begin(c, cap_time(), 8);
    *p++ = kind;
    p = cap_put_varint(p, pin);
    *p++ = v;
    cap_end(c, p);
}

/* bytes with a tag, a number (driver, direction) and a direction byte; long runs in pieces */
static void cap_blob(int kind, int index, int dir, const uint8_t *buf, int size)
{
    Capture *c = cap_now;
    int64_t now = cap_time();

    while (size > 0) {
        int n = MIN(size, 4096);
        uint8_t *p = cap_begin(c, now, n + 16);

        *p++ = kind;
        if (index >= 0) {
            p = cap_put_varint(p, index);
        }
        *p++ = dir;
        p = cap_put_varint(p, n);
        memcpy(p, buf, n);
        cap_end(c, p + n);
        buf += n;
        size -= n;
    }
}

static void cap_line(bool to_chip, const uint8_t *buf, int size)
{
    if (cap_now->groups & CAP_G_LINE) {
        cap_blob(CAP_K_LINE, -1, to_chip ? 0 : 1, buf, size);
    }
}

static void cap_tmc(int driver, int answer, const uint8_t *buf, int size)
{
    if (cap_now->groups & CAP_G_TMC) {
        cap_blob(CAP_K_TMC, driver, answer, buf, size);
    }
}

static void cap_adc(int channel, unsigned value)
{
    Capture *c = cap_now;
    uint8_t *p;

    if (!(c->groups & CAP_G_ADC)) {
        return;
    }
    p = cap_begin(c, cap_time(), 16);
    *p++ = CAP_K_ADC;
    p = cap_put_varint(p, channel);
    p = cap_put_varint(p, value);
    cap_end(c, p);
}

static void cap_mark(const char *text)
{
    Capture *c = cap_now;
    int n = MIN(strlen(text), 1000);
    uint8_t *p = cap_begin(c, clock_shared_now(), n + 8);

    *p++ = CAP_K_MARK;
    p = cap_put_varint(p, n);
    memcpy(p, text, n);
    cap_end(c, p + n);
}

/* the hooks: one test while no capture records */
#define CAP_PIN_OUT(pin, level)     do { if (unlikely(cap_on)) { cap_pin(CAP_K_OUT, (pin), (level)); } } while (0)
#define CAP_PIN_IN(pin, level)      do { if (unlikely(cap_on)) { cap_pin(CAP_K_IN, (pin), (level)); } } while (0)
#define CAP_LINE(to_chip, buf, n)   do { if (unlikely(cap_on)) { cap_line((to_chip), (buf), (n)); } } while (0)
#define CAP_TMC(drv, ans, buf, n)   do { if (unlikely(cap_on)) { cap_tmc((drv), (ans), (buf), (n)); } } while (0)
#define CAP_ADC(channel, value)     do { if (unlikely(cap_on)) { cap_adc((channel), (value)); } } while (0)
/* a simulated chip's pin or bytes at its engine's time `at` (QEMU_CLOCK_VIRTUAL ns) */
#define CAP_SIM_AT(at)              do { if (unlikely(cap_on)) { cap_sim_at = (at); } } while (0)
#define CAP_SIM_DONE()              do { cap_sim_at = 0; } while (0)

/* the chip says "shutdown" (Klipper's emergency stop or its own fault: KWatch): a ring armed for it is saved a little later */
static void cap_shutdown_seen(void)
{
    Capture *c = cap_now;

    if (c->ring_ns && c->on_shutdown && c->trigger_timer && !timer_pending(c->trigger_timer) && !c->saved_by[0]) {
        snprintf(c->saved_by, sizeof(c->saved_by), "klipper-shutdown: the chip said \"shutdown\"");
        timer_mod(c->trigger_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + c->post_ns);
    }
}

#define CAP_KLIPPER_SHUTDOWN()      do { if (unlikely(cap_on)) { cap_shutdown_seen(); } } while (0)
#endif  /* PRINTER_BOARDS_TEST */
