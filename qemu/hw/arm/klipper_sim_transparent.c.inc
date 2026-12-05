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
 * What is on the port is the board's (KsHw.behind: a frame given whole, the answer taken whole;
 * the times of the bytes on the wire are reckoned here, ten bits a byte).  A board without one,
 * or a KsHw without the member: nobody answers, every transparent_send ends in its timeout - on a
 * K2 Klipper then stops with "Motor connection failed".
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

KS_RESPONSE(KR_TRANSPARENT, "transparent_response oid=%c read=%*s");

#define KS_TP_MAX       60
#define KS_TP_BAUD      230400.0

typedef struct KsTransparent {
    bool busy;
    uint8_t out[KS_TP_MAX], in[KS_TP_MAX];
    int nout, nin;
    uint32_t timeout_ms;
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
    ks_send(k, KR_TRANSPARENT, (const int64_t[]){ o->oid, t->nin }, t->in, t->nin);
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
    t->nout = dlen;
    memcpy(t->out, data, dlen);
    t->timeout_ms = a[2];
    o->tm.fn = ks_tp_sent;
    ks_timer_set(k, &o->tm, k->now + ks_us(k, 200) + ks_tp_bytes(k, dlen));
}

static KsRsp *const ks_transparent_rsps[] = { KR_TRANSPARENT, NULL };

static const KsCmd ks_transparent_cmds[] = {
    { "config_transparent oid=%c", ks_config_transparent },
    { "transparent_send oid=%c write=%*s timeout_ms=%u", ks_transparent_send },
    { NULL }
};

KSIM_REGISTER(transparent, ks_transparent_cmds, ks_transparent_rsps, NULL);
