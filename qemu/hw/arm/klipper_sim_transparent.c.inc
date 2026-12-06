/*
 * Creality's "transparent" pass-through (the K2 family's tool head): the nozzle chip has a second
 * serial port with the extruder's closed-loop motor drive on it, and passes Klipper's frames to
 * it and its answers back.  For the simulated chip (klipper_sim.c.inc).
 *
 * The firmware's source is published: src/gd32/usart_transparent.c in Creality's K2 release
 * (github.com/CrealityOfficial/K2_Series_Klipper; the tool head's build, 230400 baud, is
 * src/configs/F008_noz0_130_G30_defconfig).  The model was first written without it, from the
 * compiled firmware read as data (the K2's noz0_110_G30 1.1.0.48: the two handlers, the timer
 * that sends and receives, the part of the main loop that answers) and from the emulated
 * chip's recorded lines, and then compared with that file: it agreed but for a length byte of
 * 253 to 255, which the firmware's one-byte sum turns into a frame of 0 to 2 bytes (now as the
 * firmware has it).  No code of theirs is in here.  What the frames mean - the closed-loop
 * drive's protocol - is not published as source: Creality's Klipper speaks it from a compiled
 * module (klippy/extras/motor_control_wrapper.cpython-39.so in the same repository); the drive
 * here is the board's model, made from recordings.
 *
 *   config_transparent oid          makes the oid (the port: 230400 baud).
 *   transparent_send oid write timeout_ms    the bytes (60 at most: more stops the chip, "data is
 *       too long") go out on the port 0.2 ms later.  Then the chip listens: the third byte of what
 *       comes is the frame's length less 3; when that many bytes are in, they are sent on as
 *       transparent_response.  When no byte comes for timeout_ms - from the last byte sent, or the
 *       last received - the answer is a transparent_response with nothing in it.  A frame that says
 *       it is longer than 60 bytes: an empty answer too.  A transparent_send while one is still
 *       under way is dropped without a word.
 *   Left as they are, against the published code: the firmware looks at the port every five bit
 *   times (21.7 us) and so sends, notices a byte and notices the timeout up to that much later;
 *   it counts the timeout from the moment the last byte is handed to the port, one byte's time
 *   before it has left; a timeout above 2500 ms is counted in whole seconds first.  The
 *   mainboard's builds have the commands too (460800 baud); Creality's Klipper does not use
 *   them, and the times here are the tool head's.
 *
 * The K3's tool head (noz1_100_G30, the commands with a sequence number; read as data, not run:
 * transparent_send at 0x08003904, the port's timer at 0x080033c4, the answer in the main loop at
 * 0x08009440) does the same on the wire, and answers otherwise:
 *   transparent_send oid seq write timeout_ms    the seq of the last answer made again: that answer
 *       again, as it was (seq, status, bytes).  Else, one still under way: status 2, no bytes.  A
 *       write of 0 or more than 60 bytes: status 3, no bytes (no shutdown).  Else the bytes go out
 *       as above, and what comes back is taken as a frame: bytes before an 0xF7 are passed over
 *       (each one starts the wait again); the frame's third byte L must be 3 to 57 - else status
 *       4 (3 when L + 3 is more than 60) and no bytes - and the frame is L + 3 bytes; once they
 *       are in, a CRC-8 (polynomial 0x07, from 0) of its bytes from the third to the last but one
 *       must be its last byte: status 0 and the frame, else status 4 and no bytes.  No byte for
 *       timeout_ms: status 1, no bytes.  The answer, whatever it is, is kept for a repeat.
 *   (Status 5, an error on the line, cannot happen here.)
 *
 * What is on the port is the board's (KsHw.behind: a frame given whole, the answer taken whole;
 * the times of the bytes on the wire are reckoned here, ten bits a byte).  A board without one,
 * or a KsHw without the member: nobody answers, every transparent_send ends in its timeout - on a
 * K2 Klipper then stops with "Motor connection failed".
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_TRANSPARENT, "transparent_response oid=%c read=%*s");
KS_RESPONSE(KR_TRANSPARENT_SEQ, "transparent_response oid=%c seq=%u status=%c read=%*s");

#define KS_TP_MAX       60
#define KS_TP_BAUD      230400.0

typedef struct KsTransparent {
    bool busy;
    uint8_t out[KS_TP_MAX], in[KS_TP_MAX];
    int nout, nin;
    uint32_t timeout_ms;
    /* the form with a sequence number (the K3's): the one under way, its status; the last answer made */
    bool seq_form, have_last;
    uint32_t seq, last_seq;
    uint8_t status, last_status, last[KS_TP_MAX];
    int nlast;
} KsTransparent;

static void ks_tp_stop(KSim *k, KsObj *o);
KS_KIND(KO_TRANSPARENT, ks_tp_stop, NULL, sizeof(KsTransparent));
#define ks_tp(o)        ((KsTransparent *)(o)->x)

static void ks_tp_stop(KSim *k, KsObj *o)
{
    ks_tp(o)->busy = false;
}

static uint64_t ks_tp_bytes(KSim *k, int n)
{
    return ks_us(k, n * 10 * 1e6 / KS_TP_BAUD);
}

/* the answer goes to Klipper: what came (nin), or nothing */
static void ks_tp_answer(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsTransparent *t = ks_tp(o);

    t->busy = false;
    if (t->seq_form) {
        /* (kept for a repeat of its seq) */
        t->have_last = true;
        t->last_seq = t->seq;
        t->last_status = t->status;
        t->nlast = t->nin;
        memcpy(t->last, t->in, t->nin);
        ks_send(k, KR_TRANSPARENT_SEQ, (const int64_t[]){ o->oid, t->seq, t->status, t->nin }, t->in, t->nin);
        return;
    }
    ks_send(k, KR_TRANSPARENT, (const int64_t[]){ o->oid, t->nin }, t->in, t->nin);
}

/* the K3's check of a frame: CRC-8, polynomial 0x07, from 0, over its bytes from the third to the last but one */
static uint8_t ks_tp_crc8(const uint8_t *p, int n)
{
    uint8_t c = 0;
    int i, b;

    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (b = 0; b < 8; b++) {
            c = c & 0x80 ? (uint8_t)(c << 1) ^ 0x07 : (uint8_t)(c << 1);
        }
    }
    return c;
}

/* ... the K3's form: what came is taken as its firmware takes it, byte by byte (the times: ten bits a byte) */
static void ks_tp_sent_seq(KSim *k, KsTimer *tm, const uint8_t *in, int n)
{
    KsObj *o = tm->obj;
    KsTransparent *t = ks_tp(o);
    uint64_t turn = ks_us(k, 200), timeout = ks_us(k, (double)t->timeout_ms * 1000);
    int i, start = 0, want = 0;

    t->nin = 0;
    while (start < n && in[start] != 0xf7) {
        start++;                        /* (passed over; the wait starts again from each) */
    }
    for (i = start; i < n; i++) {
        int got = i - start + 1;

        if (got == 3) {
            int l = in[i];

            if (l < 3 || l > 57) {
                t->status = l + 3 > KS_TP_MAX ? 3 : 4;
                ks_timer_set(k, tm, k->now + turn + ks_tp_bytes(k, i + 1));
                return;
            }
            want = l + 3;
        }
        if (want && got == want) {
            bool good = ks_tp_crc8(in + start + 2, want - 3) == in[start + want - 1];

            t->status = good ? 0 : 4;
            if (good) {
                t->nin = want;
                memcpy(t->in, in + start, want);
            }
            ks_timer_set(k, tm, k->now + turn + ks_tp_bytes(k, i + 1));
            return;
        }
    }
    /* nothing, or less than a frame: the wait runs out after the last byte there was */
    t->status = 1;
    ks_timer_set(k, tm, k->now + (n > 0 ? turn + ks_tp_bytes(k, n) : 0) + timeout);
}

/* the last byte has gone out: what is on the port has the frame, and its answer comes byte by byte */
static void ks_tp_sent(KSim *k, KsTimer *tm)
{
    KsObj *o = tm->obj;
    KsTransparent *t = ks_tp(o);
    uint8_t in[256];
    int n = k->hw.behind ? k->hw.behind(k->hw.opaque, t->out, t->nout, in, sizeof(in)) : 0;
    uint64_t turn = ks_us(k, 200), timeout = ks_us(k, (double)t->timeout_ms * 1000);

    tm->fn = ks_tp_answer;
    t->nin = 0;
    if (t->seq_form) {
        ks_tp_sent_seq(k, tm, in, MIN(n, (int)sizeof(in)));
        return;
    }
    if (n >= 3) {
        /* the frame's length is its third byte and 3, kept in a byte: 253 to 255 make it 0 to 2 */
        int want = (uint8_t)(in[2] + 3);

        if (want > KS_TP_MAX) {
            ks_timer_set(k, tm, k->now + turn + ks_tp_bytes(k, 3));
            return;
        }
        /* (a length of 0 is never reached: the firmware goes on taking bytes until none comes for the timeout) */
        if (want && n >= MAX(want, 3)) {
            t->nin = want;
            memcpy(t->in, in, t->nin);
            ks_timer_set(k, tm, k->now + turn + ks_tp_bytes(k, MAX(want, 3)));
            return;
        }
    }
    /* nothing, or less than a frame: the wait runs out after the last byte there was */
    ks_timer_set(k, tm, k->now + (n > 0 ? turn + ks_tp_bytes(k, n) : 0) + timeout);
}

static void ks_config_transparent(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    ks_obj_new(k, a[0], KO_TRANSPARENT);
}

static void ks_transparent_send(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_TRANSPARENT);
    KsTransparent *t;

    if (!o || ks_tp(o)->busy) {
        return;
    }
    if (dlen > KS_TP_MAX) {
        ks_shutdown(k, "data is too long");
        return;
    }
    t = ks_tp(o);
    t->busy = true;
    t->seq_form = false;
    t->nout = dlen;
    memcpy(t->out, data, dlen);
    t->timeout_ms = a[2];
    o->tm.fn = ks_tp_sent;
    ks_timer_set(k, &o->tm, k->now + ks_us(k, 200) + ks_tp_bytes(k, dlen));
}

/* the K3's form (above): an answer at once - a repeat, busy, a wrong length - or the bytes go out */
static void ks_transparent_send_seq(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    KsObj *o = ks_obj(k, a[0], KO_TRANSPARENT);
    KsTransparent *t;
    uint32_t seq = a[1];

    if (!o) {
        return;
    }
    t = ks_tp(o);
    if (t->have_last && t->last_seq == seq) {
        ks_send(k, KR_TRANSPARENT_SEQ, (const int64_t[]){ o->oid, seq, t->last_status, t->nlast }, t->last, t->nlast);
        return;
    }
    if (t->busy || dlen < 1 || dlen > KS_TP_MAX) {
        ks_send(k, KR_TRANSPARENT_SEQ, (const int64_t[]){ o->oid, seq, t->busy ? 2 : 3, 0 }, NULL, 0);
        return;
    }
    t->busy = true;
    t->seq_form = true;
    t->seq = seq;
    t->nout = dlen;
    memcpy(t->out, data, dlen);
    t->timeout_ms = a[3];
    o->tm.fn = ks_tp_sent;
    ks_timer_set(k, &o->tm, k->now + ks_us(k, 200) + ks_tp_bytes(k, dlen));
}

static KsRsp *const ks_transparent_rsps[] = { KR_TRANSPARENT, KR_TRANSPARENT_SEQ, NULL };

static const KsCmd ks_transparent_cmds[] = {
    { "config_transparent oid=%c", ks_config_transparent },
    { "transparent_send oid=%c write=%*s timeout_ms=%u", ks_transparent_send },
    { "transparent_send oid=%c seq=%u write=%*s timeout_ms=%u", ks_transparent_send_seq },
    { NULL }
};

KSIM_REGISTER(transparent, ks_transparent_cmds, ks_transparent_rsps, NULL);
