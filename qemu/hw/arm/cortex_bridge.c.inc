/*
 * A Cortex Bridge (OpenAMS): the USB device that joins up to four Bambu Lab AMS units to a Klipper
 * printer (`scribbler attach ID cortex-bridge`).  printer_boards.c includes this file, so the AMS
 * units are simulated chips of the same engine (klipper_sim.c.inc, family klipper_sim_oams.c.inc).
 *
 * What the printer sees, as OpenAMS's own software finds a bridge (cortex_bridge/relay.py,
 * updater.py, install_helpers/cortex-bridge.sh):
 *   - a full-speed CDC-ACM device 1a86:fe11, product "Cortex Bridge", manufacturer "OpenAMS" - a
 *     bridge running lab (development) firmware, which is what this is: OpenAMS sends it none of
 *     the production firmware's requests (identity, attestation, support snapshot, kit, AMS
 *     numbering reset, AMS update) and asks for no "genuine" check.  Serial number "CB" and 12
 *     hexadecimal digits;
 *   - on its one serial port, the runtime mux, protocol version 4 (cortex_bridge/cortexd.py):
 *     messages of a 4-byte header (version, type, length big-endian) and a payload.  ROSTER (the
 *     units: generation, count, uid and flags each) as soon as DTR rises, and again every second
 *     until the host speaks; HOST_DATA (a uid and exactly one Klipper frame) from the host;
 *     NODE_DATA (a uid, the credits given back, whole Klipper frames) to it.  Four credits a unit:
 *     each HOST_DATA takes one, and the frame's credit comes back once the unit has it.  DTR
 *     falling ends the session (what the bridge has queued for the host is dropped).
 * Each unit is a Klipper MCU of its own behind the mux; the bridge passes its Klipper bytes
 * unchanged.  A unit's reset (Klipper's "reset", restart_method: command) shows it offline in the
 * roster, then online again, as a real bridge does for a unit that restarts.
 *
 * Not modelled: the bridge's own firmware and its update receiver (1a86:fe10): a 1200-baud touch is
 * noted and ignored; the production messages above (one that comes anyway is noted and dropped).
 *
 * Without QEMU, the mux and the units:  cc -DCORTEX_BRIDGE_TEST -x c -o t cortex_bridge.c.inc -lz -lm && ./t
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifdef CORTEX_BRIDGE_TEST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <math.h>
#include <zlib.h>
#include "klipper_sim.c.inc"
#include "creality_cfs.h"
#define qatomic_read(p)     (*(p))
#define qatomic_set(p, v)   (*(p) = (v))
#endif

#ifndef G_GNUC_PRINTF
#define G_GNUC_PRINTF(f, a) __attribute__((format(printf, f, a)))
#endif

#define CB_VERSION      4
#define CB_HEADER       4
#define CB_UID          6
#define CB_NODES        4
#define CB_CREDITS      4
#define CB_SERIAL_MAX   64              /* a Klipper frame at most, and the frames of one NODE_DATA */
#define CB_ROSTER_NS    1000000000LL    /* the roster again, until the host speaks */
#define CB_RESTART_NS   300000000LL     /* a unit that resets is offline this long (chosen) */
#define CB_IN_MAX       4096
/* the filament path (filament_path.c.inc), all chosen: */
#define CB_AMS_TUBE     1000.0          /* mm of tube from an AMS to the splitter (each unit's own: units=) */
#define CB_SPLIT_TUBE   150.0           /* ... from the splitter to Bambu's buffer (split-tube=) */
#define CB_BUF_TUBE     450.0           /* ... from the buffer to the head (buffer-tube=) */
#define CB_BUF_TRAVEL   20.0            /* the buffer's travel, mm (0.5 of it: at rest) */
#define CB_GEARS        25.0            /* mm from the head's entry to the extruder's gears (as the CFS's) */
#define CB_CUTTER       15.0            /* ... to the cutter's blade: 10 mm above the gears */
#define CB_NOZZLE       90.0            /* ... to the nozzle (the CFS's 25 + 65) */
#define CB_INLET        200.0           /* mm from a bay's inlet to the AMS's hub (as the CFS's) */
#define CB_SLICE        0.002           /* s: the motion is reckoned in steps no longer than this */
#define CB_WORLD_NS     10000000LL      /* while a motor turns: the motion looked at this often */
#define CB_LOOK_NS      50000000LL      /* while filament is out to the head: ... this often (the extruder may move it) */

enum { CB_ROSTER = 1, CB_HOST_DATA = 2, CB_NODE_DATA = 3, CB_LAST_TYPE = 15 };

typedef struct CbMux CbMux;

typedef struct CbNode {
    CbMux *mux;
    int index;
    char model[8];                      /* "ams1", "ams2", "ams_ht" */
    char name[16];                      /* "ams1" ...: scribbler's name for it (the part's; ams + its place by default) */
    uint8_t uid[CB_UID], identity[12];
    bool powered;                       /* its cable in the chain (with the bridge's 24 V: reachable) */
    bool online;                        /* as the roster says (false while it restarts) */
    int64_t back_at;                    /* a restart: online again at this time (0: none) */
    int credits;                        /* given back to the host, not yet sent */
    KSim *k;
    uint8_t *blob;                      /* the dictionary as identify gives it out (compressed) */
    uint32_t blob_len;
    uint64_t mhz;                       /* its clock, in MHz */
    int64_t t0;                         /* the time at its clock 0 */
    uint8_t out[1024];                  /* its frames for the host, not yet sent */
    int out_len;
    uint64_t frames_in, frames_out;
    double tube;                        /* mm of tube from it to the splitter */
    char spool[4][64];                  /* the person's word for each bay's spool (for the store: the same spool?) */
} CbNode;

struct CbMux {
    CbNode node[CB_NODES];
    int n;
    uint32_t generation;
    bool power;                         /* the bridge's 24 V (the units' power) */
    bool session;                       /* DTR high */
    bool spoke;                         /* the host said something in this session */
    int64_t roster_at;
    uint8_t in[CB_IN_MAX];
    int in_len;
    int64_t now;
    bool started;                       /* the units' programs run (cb_start) */
    uint64_t messages_in, messages_out, dropped, refused;
    double split_tube, buf_tube;        /* mm: the splitter to Bambu's buffer, the buffer to the head */
    /* the filament path the units share: their tubes to the splitter, Bambu's buffer, the head */
    FpPaths fp;
    int64_t world_at;                   /* the motion is reckoned up to here (0: not yet) */
    CfsLink *link;                      /* the head's, shared with the simulated machine (NULL: none) */
    double e_mm, e_seen;                /* the head's extruder, as the machine says it */
    uint32_t cuts, cuts_seen, cut;      /* its cutter's cuts; those that cut filament of ours */
    bool machine;                       /* the machine has spoken */
    bool buffer_stuck;                  /* the person's: Bambu's buffer's slider sticks ... */
    double stuck_at;                    /* ... here */
    /* the device around it */
    void *opaque;
    void (*send)(void *opaque, const uint8_t *buf, int len);      /* bytes to the host */
    void (*wake)(void *opaque, int node, int64_t at);             /* run the node's engine at this time (INT64_MAX: nothing waits) */
    void (*note)(void *opaque, const char *text);                 /* for the log */
    void (*world)(void *opaque, int64_t at);                      /* reckon the motion again at this time (INT64_MAX: no need) */
};

static void G_GNUC_PRINTF(2, 3) cb_note(CbMux *m, const char *fmt, ...)
{
    char text[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (m->note) {
        m->note(m->opaque, text);
    }
}

static void cb_world(CbMux *m, int64_t now);
static int64_t cb_world_next(const CbMux *m, int64_t now);

/* ---- clocks: a unit's clock (integral MHz) from the bridge's time in ns, and back ---- */

static uint64_t cb_clock(const CbNode *n, int64_t ns)
{
    uint64_t rel = ns > n->t0 ? (uint64_t)(ns - n->t0) : 0;

    return rel / 1000 * n->mhz + rel % 1000 * n->mhz / 1000;
}

static int64_t cb_ns(const CbNode *n, uint64_t clock)
{
    return n->t0 + (int64_t)(clock / n->mhz * 1000 + (clock % n->mhz * 1000 + n->mhz - 1) / n->mhz);
}

/* ---- messages to the host ---- */

static void cb_message(CbMux *m, int type, const uint8_t *payload, int len)
{
    uint8_t b[CB_HEADER + 512];

    if (!m->session || len > 512) {
        return;
    }
    b[0] = CB_VERSION;
    b[1] = type;
    b[2] = len >> 8;
    b[3] = len;
    memcpy(b + CB_HEADER, payload, len);
    m->messages_out++;
    m->send(m->opaque, b, CB_HEADER + len);
}

/* the roster: every unit the bridge serves (its virtual MCU: whether the AMS is reachable is the link's business), online or restarting */
static void cb_roster(CbMux *m)
{
    uint8_t p[5 + CB_NODES * (CB_UID + 1)];
    int i, count = 0;

    p[0] = m->generation >> 24;
    p[1] = m->generation >> 16;
    p[2] = m->generation >> 8;
    p[3] = m->generation;
    for (i = 0; i < m->n; i++) {
        CbNode *n = &m->node[i];

        {
            memcpy(p + 5 + count * (CB_UID + 1), n->uid, CB_UID);
            p[5 + count * (CB_UID + 1) + CB_UID] = n->online ? 1 : 0;
            count++;
        }
    }
    p[4] = count;
    cb_message(m, CB_ROSTER, p, 5 + count * (CB_UID + 1));
}

/* the roster changed: a new generation, told at once */
static void cb_roster_changed(CbMux *m)
{
    m->generation++;
    cb_roster(m);
}

/* a unit's frames and the credits it gives back, as NODE_DATA messages of at most 64 bytes of whole frames */
static void cb_flush(CbNode *n)
{
    CbMux *m = n->mux;
    uint8_t p[CB_UID + 1 + CB_SERIAL_MAX];
    int at = 0;

    if (!m->session || !n->online) {
        n->out_len = 0;
        n->credits = 0;
        return;
    }
    while (at < n->out_len || n->credits) {
        int len = 0;

        while (at + len < n->out_len && len + n->out[at + len] <= CB_SERIAL_MAX) {
            len += n->out[at + len];
        }
        memcpy(p, n->uid, CB_UID);
        p[CB_UID] = n->credits;
        memcpy(p + CB_UID + 1, n->out + at, len);
        n->credits = 0;
        at += len;
        cb_message(m, CB_NODE_DATA, p, CB_UID + 1 + len);
        if (!len && at < n->out_len) {
            break;                      /* (not a frame: cannot happen, the engine sends whole blocks) */
        }
    }
    n->out_len = 0;
}

/* ---- the units' engines ---- */

static void cb_ks_send(void *opaque, const uint8_t *buf, int len)
{
    CbNode *n = opaque;

    n->frames_out++;
    if (!n->mux->session || !n->online || len < 5 || len > CB_SERIAL_MAX) {
        return;                         /* nobody to hear it: the host's session or the unit's is gone */
    }
    if (n->out_len + len > (int)sizeof(n->out)) {
        n->mux->dropped++;
        return;
    }
    memcpy(n->out + n->out_len, buf, len);
    n->out_len += len;
}

static void cb_ks_wake(void *opaque, uint64_t clock)
{
    CbNode *n = opaque;

    if (n->back_at) {
        clock = UINT64_MAX;             /* (restarting: nothing runs until it is back) */
    }
    n->mux->wake(n->mux->opaque, n->index, n->back_at ? n->back_at : clock == UINT64_MAX ? INT64_MAX : cb_ns(n, clock));
}

static void cb_ks_pin_out(void *opaque, int pin, int level)
{
}

static void cb_ks_pin_input(void *opaque, int pin, int pull)
{
}

static int cb_ks_pin_in(void *opaque, int pin)
{
    return 0;
}

static unsigned cb_ks_adc(void *opaque, int pin)
{
    return 0;
}

/* Klipper's "reset": the unit restarts - offline in the roster, back a moment later */
static void cb_ks_restart(void *opaque)
{
    CbNode *n = opaque;

    n->online = false;
    n->back_at = n->mux->now + CB_RESTART_NS;
    n->out_len = 0;
    n->credits = 0;
    cb_roster_changed(n->mux);
    n->mux->wake(n->mux->opaque, n->index, n->back_at);
}

static void cb_ks_say(void *opaque, const char *text)
{
    CbNode *n = opaque;

    cb_note(n->mux, "%s: %s", n->name, text);
}

/* the unit's program starts: its clock from 0 now */
static void cb_node_start(CbNode *n)
{
    n->t0 = n->mux->now;
    n->back_at = 0;
    n->online = true;
    ksim_restart(n->k, 0);
    n->out_len = 0;                     /* (nothing it said before anyone could hear) */
}

/* run what is due in the unit's engine, and send what it said */
static void cb_node_run(CbNode *n, int64_t now)
{
    CbMux *m = n->mux;

    m->now = now;
    cb_world(m, now);
    if (n->back_at && now >= n->back_at) {
        cb_node_start(n);
        cb_roster_changed(m);
        return;
    }
    if (n->back_at) {
        m->wake(m->opaque, n->index, n->back_at);
        return;
    }
    if (n->online) {
        ksim_run(n->k, cb_clock(n, now));
        cb_flush(n);
    }
}

/* a unit's own tube to the splitter (mm): its filament's way from the hub to the head */
static void cb_node_tube(CbNode *n, double tube)
{
    n->tube = tube;
    KS_OAMS(n->k)->fil.tube = tube + n->mux->split_tube + n->mux->buf_tube;
}

/* the tubes after the splitter (mm): to Bambu's buffer, and from it to the head */
static void cb_tubes(CbMux *m, double split, double buf)
{
    int i;

    m->split_tube = split;
    m->buf_tube = buf;
    m->fp.tube = CB_AMS_TUBE + split + buf;
    m->fp.joint = split + buf;
    m->fp.xbuf_at = buf;
    for (i = 0; i < m->n; i++) {
        cb_node_tube(&m->node[i], m->node[i].tube);
    }
}

/*
 * A unit of this model ("ams1", "ams2", "ams_ht") in the chain's place `index`, its uid and identity
 * (12 bytes).  False: no such model, or no dictionary.
 */
static bool cb_node_make(CbMux *m, int index, const char *model, const uint8_t uid[CB_UID], const uint8_t identity[12])
{
    CbNode *n = &m->node[index];
    KsHw hw = { 0 };
    char *json = ks_oams_dictionary(model, "cortex-bridge-lab-1");
    uLongf len;

    if (!json) {
        return false;
    }
    memset(n, 0, sizeof(*n));
    n->mux = m;
    n->index = index;
    snprintf(n->model, sizeof(n->model), "%s", model);
    snprintf(n->name, sizeof(n->name), "ams%d", index + 1);
    memcpy(n->uid, uid, CB_UID);
    memcpy(n->identity, identity, 12);
    len = compressBound(strlen(json));
    n->blob = malloc(len);
    if (compress2(n->blob, &len, (const Bytef *)json, strlen(json), 9) != Z_OK) {
        free(json);
        return false;
    }
    n->blob_len = len;
    hw.opaque = n;
    hw.send = cb_ks_send;
    hw.wake_at = cb_ks_wake;
    hw.pin_out = cb_ks_pin_out;
    hw.pin_input = cb_ks_pin_input;
    hw.pin_in = cb_ks_pin_in;
    hw.adc = cb_ks_adc;
    hw.restart = cb_ks_restart;
    hw.say = cb_ks_say;
    n->k = ksim_new_with(&hw, n->name, json, strlen(json), n->blob, n->blob_len, 16, NULL);
    free(json);
    if (!n->k) {
        return false;
    }
    n->mhz = (uint64_t)(n->k->freq / 1e6 + 0.5);
    ks_oams_set_identity(n->k, identity);
    KS_OAMS(n->k)->fp = &m->fp;
    cb_node_tube(n, CB_AMS_TUBE);
    fp_add(&m->fp, &KS_OAMS(n->k)->fil, index);
    n->powered = true;
    if (index >= m->n) {
        m->n = index + 1;
    }
    return true;
}

/*
 * Each AMS's link: its virtual MCU is the bridge's, so its Klipper session goes on whether or not the AMS
 * is there; what the host hears is the link (ams_link_status, C1 7.2): unreachable while the AMS's cable
 * or the bridge's 24 V is off.  Its operation in flight fails then, and nothing moves.
 */
static void cb_links(CbMux *m)
{
    int i;

    for (i = 0; i < m->n; i++) {
        CbNode *n = &m->node[i];

        ks_oams_set_link(n->k, m->power && n->powered);
        cb_flush(n);
    }
}

/* the bridge's 24 V: every AMS loses power, or has it back */
static void cb_power(CbMux *m, bool on)
{
    m->power = on;
    cb_links(m);
}

/* a unit's 6-pin cable: it and every unit behind it in the chain are cut off (or back) */
static void cb_chain(CbMux *m, int index, bool on)
{
    int i;

    for (i = index; i < m->n; i++) {
        m->node[i].powered = on;
    }
    cb_links(m);
}

/* ---- from the host ---- */

static CbNode *cb_find(CbMux *m, const uint8_t *uid)
{
    int i;

    for (i = 0; i < m->n; i++) {
        if (!memcmp(m->node[i].uid, uid, CB_UID)) {
            return &m->node[i];
        }
    }
    return NULL;
}

static void cb_host_data(CbMux *m, const uint8_t *p, int len)
{
    CbNode *n;
    int flen;

    if (len < CB_UID + 5 || len > CB_UID + CB_SERIAL_MAX) {
        m->refused++;
        cb_note(m, "HOST_DATA of %d bytes refused", len);
        return;
    }
    n = cb_find(m, p);
    flen = len - CB_UID;
    if (p[CB_UID] != flen || p[len - 1] != 0x7e) {
        m->refused++;
        cb_note(m, "HOST_DATA that is not one Klipper frame refused");
        return;
    }
    if (!n || !n->online) {
        m->dropped++;                   /* for a unit that is not there: lost, as on the unit's bus */
        return;
    }
    n->frames_in++;
    n->credits++;
    cb_world(m, m->now);
    ksim_rx(n->k, p + CB_UID, flen, cb_clock(n, m->now));
    cb_flush(n);
    if (m->world) {
        m->world(m->opaque, cb_world_next(m, m->now));
    }
}

static void cb_take(CbMux *m, int type, const uint8_t *p, int len)
{
    m->messages_in++;
    m->spoke = true;
    if (type == CB_HOST_DATA) {
        cb_host_data(m, p, len);
    } else {
        /* the production firmware's requests: a lab image is never sent one (relay.py) */
        m->refused++;
        cb_note(m, "message type %d is the production firmware's: dropped (this bridge runs lab firmware)", type);
    }
}

/* bytes from the host (the device's OUT pipe) */
static void cb_rx(CbMux *m, const uint8_t *buf, int len, int64_t now)
{
    m->now = now;
    if (!m->session) {
        return;                         /* (DTR low: the bridge takes nothing) */
    }
    if (len > CB_IN_MAX - m->in_len) {
        len = CB_IN_MAX - m->in_len;
    }
    memcpy(m->in + m->in_len, buf, len);
    m->in_len += len;
    while (m->in_len >= CB_HEADER) {
        int plen = m->in[2] << 8 | m->in[3];

        if (m->in[0] != CB_VERSION || !m->in[1] || m->in[1] > CB_LAST_TYPE || plen > 512) {
            /* a stream fault: nothing to resynchronise on but the next session; what came is dropped */
            m->refused++;
            cb_note(m, "the host's stream is not runtime mux v%d (%02x %02x): dropped", CB_VERSION, m->in[0], m->in[1]);
            m->in_len = 0;
            return;
        }
        if (m->in_len < CB_HEADER + plen) {
            break;
        }
        cb_take(m, m->in[1], m->in + CB_HEADER, plen);
        memmove(m->in, m->in + CB_HEADER + plen, m->in_len - CB_HEADER - plen);
        m->in_len -= CB_HEADER + plen;
    }
}

/* DTR, as SET_CONTROL_LINE_STATE sets it: rising, a session begins with the roster; falling, it ends */
static void cb_dtr(CbMux *m, bool high, int64_t now)
{
    int i;

    m->now = now;
    if (high == m->session) {
        return;
    }
    m->session = high;
    m->in_len = 0;
    m->spoke = false;
    for (i = 0; i < m->n; i++) {
        m->node[i].out_len = m->node[i].credits = 0;
    }
    if (high) {
        cb_roster(m);
        m->roster_at = now + CB_ROSTER_NS;
    }
}

/* the bridge's own time: the roster repeated while the host is silent; returns when it wants to be called again */
static int64_t cb_tick(CbMux *m, int64_t now)
{
    m->now = now;
    if (m->session && !m->spoke && now >= m->roster_at) {
        cb_roster(m);
        m->roster_at = now + CB_ROSTER_NS;
    }
    return m->session && !m->spoke ? m->roster_at : INT64_MAX;
}

static void cb_init(CbMux *m)
{
    m->power = true;
    m->generation = 1;
    m->fp.gears = CB_GEARS;
    m->fp.cutter = CB_CUTTER;
    m->fp.nozzle = CB_NOZZLE;
    m->fp.inlet = CB_INLET;
    cb_tubes(m, CB_SPLIT_TUBE, CB_BUF_TUBE);
    m->fp.xtravel[0] = CB_BUF_TRAVEL;
    m->fp.xrest = 0.5;
    m->fp.xslack[0] = CB_BUF_TRAVEL * m->fp.xrest;
    m->fp.detach = true;
    fp_init(&m->fp);
}

/* the buffer's reading the bridge relays to every unit (0 stretched .. 1 compressed) */
static float cb_fps(const CbMux *m)
{
    return m->fp.xslack[0] / m->fp.xtravel[0];
}

/* something of ours is beyond a hub (the extruder may move it), or a motor turns */
static int cb_busy(const CbMux *m)
{
    int i, busy = 0;

    for (i = 0; i < FP_LOOSE; i++) {
        busy |= m->fp.loose[i].out >= 0;
    }
    for (i = 0; i < m->n; i++) {
        KsOams *o = KS_OAMS(m->node[i].k);

        busy |= o->fil.out >= 0;
        if (o->fil.out >= 0 && (o->op || o->follower || o->motor != 0)) {
            return 2;
        }
    }
    return busy;
}

/* the units' filament at the head's entry: 1 + 4 * unit + bay, 0 none (a loose piece: as its unit's) */
static int cb_at_head(const CbMux *m)
{
    int i;

    for (i = 0; i < m->n; i++) {
        const FpFil *f = &KS_OAMS(m->node[i].k)->fil;

        if (fp_at_head(&m->fp, f)) {
            return 1 + 4 * i + f->out;
        }
    }
    for (i = 0; i < FP_LOOSE; i++) {
        if (fp_at_head(&m->fp, &m->fp.loose[i])) {
            return 1 + 4 * m->fp.loose[i].unit + m->fp.loose[i].out;
        }
    }
    return 0;
}

/*
 * The motion up to `now` (the bridge's time): what the machine says of the head (its extruder, its cutter's
 * cuts) first, then every unit's filament and the loose pieces in slices of CB_SLICE, the buffer's reading
 * relayed to each unit as it goes; then what the machine is told (the filament at the head's entry).
 */
static void cb_world(CbMux *m, int64_t now)
{
    double dt, de[FP_PATHS] = { 0 };
    int64_t from = m->world_at;
    int steps, k, i;

    if (m->link && qatomic_read(&m->link->machine_seq)) {
        double e = m->link->e_mm;
        uint32_t cuts = qatomic_read(&m->link->cuts);

        if (!m->machine) {
            m->machine = true;
            m->e_seen = e;
            m->cuts_seen = cuts;
        }
        m->e_mm = e;
        m->cuts = cuts;
    }
    if (!from || now <= from) {
        m->world_at = now > from ? now : from;
        return;
    }
    if (m->cuts != m->cuts_seen) {
        m->cut += fp_cut(&m->fp, 0) > 0;
        m->cuts_seen = m->cuts;
    }
    dt = (now - from) / 1e9;
    de[0] = m->e_mm - m->e_seen;
    steps = de[0] != 0 || cb_busy(m) == 2 ? (int)(dt / CB_SLICE) + 1 : 1;
    if (steps > 5000) {
        steps = 5000;
    }
    for (k = 1; k <= steps; k++) {
        int64_t t = from + (int64_t)((now - from) * (double)k / steps);
        float fps = cb_fps(m);
        double d[FP_PATHS] = { de[0] / steps };

        for (i = 0; i < m->n; i++) {
            CbNode *n = &m->node[i];

            KS_OAMS(n->k)->fps = fps;
            ks_oams_step(n->k, cb_clock(n, t), dt / steps, d[0], m->power && n->powered && n->online);
        }
        fp_move_loose(&m->fp, d);
        if (m->buffer_stuck) {
            m->fp.xslack[0] = m->stuck_at;      /* (the filament moves on; the reading stays) */
        }
    }
    for (i = 0; i < m->n; i++) {
        KS_OAMS(m->node[i].k)->fps = cb_fps(m);
    }
    m->e_seen = m->e_mm;
    m->world_at = now;
    if (m->link) {
        qatomic_set(&m->link->at_toolhead, cb_at_head(m));
        qatomic_set(&m->link->xbuf_um, -1);         /* (Bambu's buffer is wired to the bridge, not to the printer) */
        qatomic_set(&m->link->box_seq, m->link->box_seq + 1);
    }
}

/* when the motion wants reckoning again */
static int64_t cb_world_next(const CbMux *m, int64_t now)
{
    int busy = cb_busy(m);

    return busy == 2 ? now + CB_WORLD_NS : busy || m->link ? now + CB_LOOK_NS : INT64_MAX;
}

static void cb_start(CbMux *m, int64_t now)
{
    int i;

    m->now = now;
    m->world_at = now ? now : 1;
    m->started = true;
    for (i = 0; i < m->n; i++) {
        cb_node_start(&m->node[i]);
    }
}

/* ---- the person at the printer: spools in the bays ---- */

/* "pla/E53935/80/bambu:GFA00", "petg/00AE42/100" (no tag), "none": a bay's spool; false: not such a word */
static bool cb_spool(const char *word, bool *present, int *tag, KsOamsTag *t, int *percent, char *why, size_t why_len)
{
    static const struct { const char *material, *code; uint16_t lo, hi; } kinds[] = {
        { "PLA", "GFA00", 190, 230 }, { "PETG", "GFG00", 230, 260 }, { "ABS", "GFB00", 240, 270 }, { "ASA", NULL, 240, 270 },
        { "TPU", NULL, 200, 250 }, { "PA", NULL, 260, 290 }, { "PC", NULL, 260, 290 }, { "PVA", NULL, 190, 220 },
    };
    char buf[96], *part[5] = { 0 };
    int i, np = 0;
    unsigned rgb;

    memset(t, 0, sizeof(*t));
    *present = false;
    *tag = 0;
    *percent = 100;
    if (!strcmp(word, "none")) {
        return true;
    }
    snprintf(buf, sizeof(buf), "%s", word);
    for (part[np++] = strtok(buf, "/"); np < 5 && (part[np] = strtok(NULL, "/")); np++) {
    }
    for (i = 0; i < (int)(sizeof(kinds) / sizeof(kinds[0])); i++) {
        const char *a = part[0] ? part[0] : "", *b = kinds[i].material;

        while (*a && *b && (*a == *b || *a == *b + 32)) {
            a++, b++;
        }
        if (!*a && !*b) {
            break;
        }
    }
    if (i == (int)(sizeof(kinds) / sizeof(kinds[0]))) {
        snprintf(why, why_len, "a spool is MATERIAL/COLOUR/PERCENT[/bambu:CODE] (PLA, PETG, ABS, ASA, TPU, PA, PC or PVA): not \"%s\"", word);
        return false;
    }
    snprintf(t->material, sizeof(t->material), "%s", kinds[i].material);
    t->nozzle_min = kinds[i].lo;
    t->nozzle_max = kinds[i].hi;
    rgb = np > 1 ? strtoul(part[1], NULL, 16) : 0xffffff;
    t->rgba = rgb << 8 | 0xff;
    if (np > 2) {
        *percent = atoi(part[2]);
        if (*percent < 0 || *percent > 100) {
            snprintf(why, why_len, "the amount left is 0 to 100 (%%): not \"%s\"", part[2]);
            return false;
        }
    }
    if (np > 3) {
        const char *code = !strncmp(part[3], "bambu:", 6) ? part[3] + 6 : !strcmp(part[3], "bambu") ? kinds[i].code : NULL;

        if (!code || strlen(code) < 1 || strlen(code) > 6) {
            snprintf(why, why_len, "a Bambu tag is bambu:CODE (the filament's code, as GFA00): not \"%s\"", part[3]);
            return false;
        }
        snprintf(t->code, sizeof(t->code), "%s", code);
        *tag = 1;
    }
    *present = true;
    return true;
}

/* n bytes from 2n hexadecimal digits */
static bool cb_hex_bytes(const char *text, size_t len, uint8_t *out, int n)
{
    int i;

    if (len != (size_t)n * 2) {
        return false;
    }
    for (i = 0; i < 2 * n; i++) {
        char c = text[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;

        if (v < 0) {
            return false;
        }
        out[i / 2] = i % 2 ? (out[i / 2] | v) : v << 4;
    }
    return true;
}

/*
 * A unit in the chain's place `index` from its word MODEL/UID/IDENTITY[/NAME[/TUBE]]: "ams2/3f09d2c41701/<24 hex>/ams1/1000"
 * (the model's name as the bridge has it: ams1, ams2 or ams_ht; 12 and 24 hexadecimal digits; scribbler's name for it,
 * "ams" and digits; its tube to the splitter in mm).  False with why: not such a word, or a uid or name the chain has.
 */
static bool cb_unit_word(CbMux *m, int index, const char *word, char *why, size_t why_len)
{
    const char *f[6] = { 0 };
    size_t len[6] = { 0 };
    char model[8], name[16];
    uint8_t uid[CB_UID], identity[12];
    double tube = CB_AMS_TUBE;
    int nf = 0, i;

    for (f[0] = word; nf < 6; nf++) {
        const char *slash = strchr(f[nf], '/');

        len[nf] = slash ? (size_t)(slash - f[nf]) : strlen(f[nf]);
        if (!slash) {
            nf++;
            break;
        }
        f[nf + 1] = slash + 1;
    }
    if (nf < 3 || nf > 5 || len[0] >= sizeof(model) || !cb_hex_bytes(f[1], len[1], uid, CB_UID) ||
        !cb_hex_bytes(f[2], len[2], identity, 12)) {
        snprintf(why, why_len, "an AMS is MODEL/UID/IDENTITY[/NAME[/TUBE]] (ams1, ams2 or ams_ht; 12 and 24 hexadecimal digits), "
                 "not \"%s\"", word);
        return false;
    }
    snprintf(model, sizeof(model), "%.*s", (int)len[0], f[0]);
    snprintf(name, sizeof(name), "ams%d", index + 1);
    if (nf > 3) {
        bool ok = len[3] > 3 && len[3] < sizeof(name) && !strncmp(f[3], "ams", 3);

        for (i = 3; ok && i < (int)len[3]; i++) {
            ok = f[3][i] >= '0' && f[3][i] <= '9';
        }
        if (!ok) {
            snprintf(why, why_len, "an AMS's name is ams and a number (its words are ams1a=...): not \"%.*s\"", (int)len[3], f[3]);
            return false;
        }
        snprintf(name, sizeof(name), "%.*s", (int)len[3], f[3]);
    }
    if (nf > 4) {
        char *end;

        tube = strtod(f[4], &end);
        if (end == f[4] || *end || tube < 10 || tube > 10000) {
            snprintf(why, why_len, "an AMS's tube to the splitter is 10 to 10000 mm: not \"%s\"", f[4]);
            return false;
        }
    }
    for (i = 0; i < m->n; i++) {
        if (i != index && (!memcmp(m->node[i].uid, uid, CB_UID) || !strcmp(m->node[i].name, name))) {
            snprintf(why, why_len, "the chain has %s already (or its uid)", m->node[i].name);
            return false;
        }
    }
    if (!cb_node_make(m, index, model, uid, identity)) {
        snprintf(why, why_len, "no AMS model \"%s\" (ams1, ams2 or ams_ht)", model);
        return false;
    }
    snprintf(m->node[index].name, sizeof(m->node[index].name), "%s", name);
    cb_node_tube(&m->node[index], tube);
    return true;
}

/*
 * "plug=MODEL/UID/IDENTITY/NAME/TUBE": an AMS plugged in at the end of the chain while the bridge runs.  It
 * starts at once and the roster says so (a new generation), as when its 6-pin cable goes into the last unit.
 * Behind a unit whose cable is out, it is cut off with it.
 */
static bool cb_plug(CbMux *m, const char *word, char *why, size_t why_len)
{
    int index = m->n;
    CbNode *n = &m->node[index];

    if (index >= CB_NODES) {
        snprintf(why, why_len, "a Cortex Bridge takes up to %d AMS units", CB_NODES);
        return false;
    }
    if (!cb_unit_word(m, index, word, why, why_len)) {
        return false;
    }
    n->powered = !index || m->node[index - 1].powered;
    if (m->started) {
        cb_node_start(n);
        cb_links(m);
        cb_roster_changed(m);
        if (m->wake) {
            m->wake(m->opaque, n->index, m->now);
        }
    }
    cb_note(m, "%s plugged in at the end of the chain (%d AMS)", n->name, m->n);
    return true;
}

/*
 * "unplug=NAME": the last AMS of the chain taken away while the bridge runs (its cable pulled for good); the
 * roster no longer has it.  Refused for a unit in the middle of the chain, and for one whose filament is out of
 * it, towards the head (unload it first).
 */
static bool cb_unplug(CbMux *m, const char *name, char *why, size_t why_len)
{
    CbNode *n = m->n ? &m->node[m->n - 1] : NULL;
    int i;

    if (!n || strcmp(n->name, name)) {
        for (i = 0; i + 1 < m->n && strcmp(m->node[i].name, name); i++) {
        }
        snprintf(why, why_len, i + 1 < m->n ? "%s is not the last AMS of the chain: unplug the ones behind it first"
                                             : "the chain has no %s", name);
        return false;
    }
    if (KS_OAMS(n->k)->fil.out >= 0) {
        snprintf(why, why_len, "%s's filament is out of it, towards the head: unload it first", name);
        return false;
    }
    if (m->wake) {
        m->wake(m->opaque, n->index, INT64_MAX);
    }
    fp_remove(&m->fp, &KS_OAMS(n->k)->fil);
    ksim_free(n->k);
    free(n->blob);
    memset(n, 0, sizeof(*n));
    m->n--;
    if (m->started) {
        cb_roster_changed(m);
    }
    cb_note(m, "%s unplugged (%d AMS left)", name, m->n);
    return true;
}

/*
 * One word of the person at the printer: "ams1a=SPOOL" (a spool in bay a of the first AMS; "none"),
 * "ams1a=out" / "=in" (its filament pulled out of the inlet, put back), "ams1a=empty" (its spool runs out
 * now), "ams1a=jam" (stuck in the AMS), "=clog" (blocked past the buffer), "=ok" (freed), "ams1a_tag=unreadable" / "=ok",
 * "ams2=off" / "=on" (its cable: it and those behind it), "bridge=off" / "=on" (the 24 V).
 * False with why: not one of them.
 */
static bool cb_control(CbMux *m, const char *word, char *why, size_t why_len)
{
    const char *eq = strchr(word, '=');
    char keybuf[32], *key = keybuf;
    const char *rest = "";
    int u = -1, b = -1;
    CbNode *n;

    if (!eq || eq - word >= (int)sizeof(keybuf)) {
        snprintf(why, why_len, "\"%s\"? amsNx=SPOOL|none|out|in, amsNx_tag=unreadable|ok, amsN=off|on, bridge=off|on", word);
        return false;
    }
    snprintf(keybuf, sizeof(keybuf), "%.*s", (int)(eq - word), word);
    eq++;
    cb_world(m, m->now);
    if (!strcmp(key, "bridge")) {
        if (strcmp(eq, "off") && strcmp(eq, "on")) {
            snprintf(why, why_len, "bridge=off or bridge=on");
            return false;
        }
        cb_power(m, !strcmp(eq, "on"));
        return true;
    }
    if (!strcmp(key, "buffer")) {
        if (strcmp(eq, "stuck") && strcmp(eq, "ok")) {
            snprintf(why, why_len, "buffer=stuck or buffer=ok");
            return false;
        }
        m->buffer_stuck = !strcmp(eq, "stuck");
        m->stuck_at = m->fp.xslack[0];
        for (u = 0; u < m->n; u++) {
            KS_OAMS(m->node[u].k)->buffer_stuck = m->buffer_stuck;
        }
        return true;
    }
    if (!strcmp(key, "plug")) {
        return cb_plug(m, eq, why, why_len);
    }
    if (!strcmp(key, "unplug")) {
        return cb_unplug(m, eq, why, why_len);
    }
    if (strncmp(key, "ams", 3) || key[3] < '0' || key[3] > '9') {
        snprintf(why, why_len, "\"%s\"? amsNx=..., amsN=off|on or bridge=off|on", key);
        return false;
    }
    /* the unit by its name: "ams" and its digits; then nothing (the unit), "_..." (its air) or a bay's letter */
    {
        size_t len = 3;
        char name[16];

        while (key[len] >= '0' && key[len] <= '9') {
            len++;
        }
        snprintf(name, sizeof(name), "%.*s", (int)len, key);
        for (u = 0; u < m->n && strcmp(m->node[u].name, name); u++) {
        }
        if (u == m->n) {
            char names[64] = "";

            for (b = 0; b < m->n; b++) {
                snprintf(names + strlen(names), sizeof(names) - strlen(names), "%s%s", b ? ", " : "", m->node[b].name);
            }
            snprintf(why, why_len, "there is no %s (the bridge's AMS units: %s)", name, m->n ? names : "none");
            return false;
        }
        n = &m->node[u];
        rest = key + len;
    }
    if (rest[0] == '_') {
        /* the unit's air and its dryer: amsN_rh=PERCENT, amsN_temp=DEGREES, amsN_door=open|closed, amsN_heater=overheat|ok, amsN_fan=stalled|ok */
        KsOams *o = KS_OAMS(n->k);
        const char *what = rest + 1;
        char *end;
        double v = strtod(eq, &end);

        if (!strcmp(what, "rh") && *eq && !*end && v >= 0 && v <= 100) {
            o->room_rh = v;
        } else if (!strcmp(what, "temp") && *eq && !*end && v >= -20 && v <= 60) {
            o->room_c = v;
        } else if (!strcmp(what, "door") && (!strcmp(eq, "open") || !strcmp(eq, "closed"))) {
            o->door_closed = !strcmp(eq, "closed");
        } else if (!strcmp(what, "heater") && (!strcmp(eq, "overheat") || !strcmp(eq, "ok"))) {
            o->heater_hot = !strcmp(eq, "overheat");
        } else if (!strcmp(what, "fan") && (!strcmp(eq, "stalled") || !strcmp(eq, "ok"))) {
            o->fan_stalled = !strcmp(eq, "stalled");
        } else {
            snprintf(why, why_len, "%s=%s? %s_rh=PERCENT, %s_temp=DEGREES (-20 to 60), %s_door=open|closed, %s_heater=overheat|ok, "
                     "%s_fan=stalled|ok", key, eq, n->name, n->name, n->name, n->name, n->name);
            return false;
        }
        return true;
    }
    if (!rest[0]) {
        if (strcmp(eq, "off") && strcmp(eq, "on")) {
            snprintf(why, why_len, "%s=off or %s=on", key, key);
            return false;
        }
        cb_chain(m, u, !strcmp(eq, "on"));
        return true;
    }
    b = rest[0] - 'a';
    if (b < 0 || b >= KS_OAMS(n->k)->bays) {
        snprintf(why, why_len, "%s has bays a to %c", n->name, 'a' + KS_OAMS(n->k)->bays - 1);
        return false;
    }
    {
        KsOamsBay *y = &KS_OAMS(n->k)->bay[b];

        if (!strcmp(rest + 1, "_tag")) {
            if (strcmp(eq, "unreadable") && strcmp(eq, "ok")) {
                snprintf(why, why_len, "%s=unreadable or %s=ok", key, key);
                return false;
            }
            if (y->tag) {
                ks_oams_set_bay(n->k, b, y->present, !strcmp(eq, "unreadable") ? 2 : 1, NULL, y->percent);
            }
        } else if (rest[1]) {
            snprintf(why, why_len, "\"%s\"? a bay is %.*s", key, (int)(rest - key + 1), key);
            return false;
        } else if (!strcmp(eq, "out") || !strcmp(eq, "in")) {
            ks_oams_set_bay(n->k, b, !strcmp(eq, "in") && y->left_mm > 0, y->tag, NULL, y->percent);
        } else if (!strcmp(eq, "empty")) {
            ks_oams_run_out(n->k, b);
        } else if (!strcmp(eq, "jam") || !strcmp(eq, "clog") || !strcmp(eq, "ok")) {
            y->jam = !strcmp(eq, "jam") || (y->jam && strcmp(eq, "ok"));
            y->clog = !strcmp(eq, "clog") || (y->clog && strcmp(eq, "ok"));
        } else {
            bool present;
            int tag, percent;
            KsOamsTag t;

            if (!cb_spool(eq, &present, &tag, &t, &percent, why, why_len)) {
                return false;
            }
            ks_oams_set_bay(n->k, b, present, tag, &t, percent);
            snprintf(n->spool[b], sizeof(n->spool[b]), "%s", eq);
        }
    }
    cb_flush(n);
    if (m->world) {
        m->world(m->opaque, cb_world_next(m, m->now));
    }
    return true;
}

/* ---- how the units were left: the store (store=FILE), kept over a restart ---- */

#define CB_PUT(...) do { if (n < max - 1) { n += snprintf(out + n, max - n, __VA_ARGS__); } if (n > max - 1) { n = max - 1; } } while (0)

static const char *cb_uid_text(const CbNode *n, char text[13])
{
    snprintf(text, 13, "%02x%02x%02x%02x%02x%02x", n->uid[0], n->uid[1], n->uid[2], n->uid[3], n->uid[4], n->uid[5]);
    return text;
}

/*
 * Lines for the next start, false while something moves:
 *   fil UID BAY TIP BUF LOADED    a unit's filament beyond its hub (LOADED 1: the host loaded it)
 *   tail UID BAY TIP TAIL         ... whose spool has ended, its tail still in the unit
 *   loose UID BAY TIP TAIL TUBE   a piece whose tail has left its unit
 *   left UID BAY MM SPOOL         what is left on a bay's spool, the person's word for that spool
 *   buffer SLACK                  Bambu's buffer, compressed so far
 *   air UID ROOM_C ROOM_RH CHAMBER_C AH DRIED   the room's air around a unit, the air inside it
 *   dry UID STATE TARGET LEFT HOLD ROTATE        a dryer's cycle (it outlives the host's session, and a restart)
 */
static bool cb_save(const CbMux *m, char *out, int max)
{
    char u[13];
    int n = 0, i, b;

    out[0] = 0;
    for (i = 0; i < m->n; i++) {
        const KsOams *o = KS_OAMS(m->node[i].k);

        if (o->op || o->motor != 0) {
            return false;               /* (while a motor turns; a print's follower that stands is written down) */
        }
    }
    for (i = 0; i < m->n; i++) {
        const CbNode *nd = &m->node[i];
        const KsOams *o = KS_OAMS(nd->k);

        cb_uid_text(nd, u);
        if (o->fil.out >= 0 && !o->fil.ended) {
            CB_PUT("fil %s %c %.1f %.1f %d\n", u, 'a' + o->fil.out, o->fil.tip, o->fil.buf, o->loaded == o->fil.out);
        } else if (o->fil.out >= 0) {
            CB_PUT("tail %s %c %.1f %.1f\n", u, 'a' + o->fil.out, o->fil.tip, o->fil.tail);
        }
        CB_PUT("air %s %.1f %.1f %.2f %.2f %d\n", u, o->room_c, o->room_rh, o->chamber_c, o->ah, o->dried);
        if (o->dryer_state != OAMS_D_OFF) {
            CB_PUT("dry %s %d %u %u %d %d\n", u, o->dryer_state, o->dryer_target, o->dryer_left_s, o->dryer_hold, o->rotate);
        }
        for (b = 0; b < o->bays; b++) {
            if (nd->spool[b][0] && strcmp(nd->spool[b], "none")) {
                CB_PUT("left %s %c %.0f %s\n", u, 'a' + b, o->bay[b].left_mm, nd->spool[b]);
            }
        }
    }
    for (i = 0; i < FP_LOOSE; i++) {
        const FpFil *f = &m->fp.loose[i];

        if (f->out >= 0 && f->unit < m->n) {
            CB_PUT("loose %s %c %.1f %.1f %.1f\n", cb_uid_text(&m->node[f->unit], u), 'a' + f->out, f->tip, f->tail, f->tube);
        }
    }
    CB_PUT("buffer %.2f\n", m->fp.xslack[0]);
    return true;
}
#undef CB_PUT

/* one line of the store, after the bays were given (cb_control): false, not understood */
static bool cb_restore(CbMux *m, const char *line)
{
    char word[8], uid[16], bay, spool[64];
    double a = 0, b = 0, c = 0;
    int loaded = 0, i, got;
    CbNode *n = NULL;

    got = sscanf(line, "%7s %15s %c %lf %lf %lf", word, uid, &bay, &a, &b, &c);
    if (got >= 2 && (!strcmp(word, "air") || !strcmp(word, "dry"))) {
        double v[5] = { 0 };
        int dried = 0;

        for (i = 0; i < m->n; i++) {
            char u[13];

            if (!strcmp(cb_uid_text(&m->node[i], u), uid)) {
                n = &m->node[i];
            }
        }
        if (!n) {
            return false;
        }
        if (!strcmp(word, "air") && sscanf(line, "%*s %*s %lf %lf %lf %lf %d", &v[0], &v[1], &v[2], &v[3], &dried) == 5) {
            KsOams *o = KS_OAMS(n->k);

            o->room_c = v[0];
            o->room_rh = v[1];
            o->chamber_c = o->heater_c = v[2];
            o->ah = v[3];
            o->dried = dried;
            return true;
        }
        if (!strcmp(word, "dry") && sscanf(line, "%*s %*s %lf %lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3], &v[4]) == 5 &&
            ks_oams_dryer(KS_OAMS(n->k)) && v[0] > OAMS_D_OFF && v[0] <= OAMS_D_FAULT) {
            KsOams *o = KS_OAMS(n->k);

            o->dryer_state = (int)v[0];
            o->dryer_target = (uint16_t)v[1];
            o->dryer_left_s = (uint32_t)v[2];
            o->dryer_hold = v[3] != 0;
            o->rotate = v[4] != 0;
            if (o->dryer_state == OAMS_D_FAULT) {
                o->dryer_state = OAMS_D_OFF;    /* (the fault's cause was the person's, not kept) */
            }
            return true;
        }
        return false;
    }
    if (got >= 2 && !strcmp(word, "buffer")) {
        m->fp.xslack[0] = atof(uid) < 0 ? 0 : atof(uid) > m->fp.xtravel[0] ? m->fp.xtravel[0] : atof(uid);
        return true;
    }
    for (i = 0; i < m->n; i++) {
        char u[13];

        if (!strcmp(cb_uid_text(&m->node[i], u), uid)) {
            n = &m->node[i];
        }
    }
    if (got < 4 || !n || bay < 'a' || bay >= 'a' + KS_OAMS(n->k)->bays) {
        return false;                   /* (a unit no longer in the chain: forgotten) */
    }
    {
        KsOams *o = KS_OAMS(n->k);
        int y = bay - 'a';

        if (!strcmp(word, "fil") && got >= 5 && sscanf(line, "%*s %*s %*c %*f %*f %d", &loaded) == 1) {
            o->fil.out = y;
            o->fil.tip = a;
            o->fil.buf = b;
            o->fil.ended = false;
            o->loaded = loaded ? y : -1;
        } else if (!strcmp(word, "tail") && got >= 5) {
            o->fil.out = y;
            o->fil.tip = a;
            o->fil.ended = true;
            o->fil.tail = b;
        } else if (!strcmp(word, "loose") && got == 6) {
            for (i = 0; i < FP_LOOSE; i++) {
                if (m->fp.loose[i].out < 0) {
                    memset(&m->fp.loose[i], 0, sizeof(FpFil));
                    m->fp.loose[i].out = y;
                    m->fp.loose[i].unit = n->index;
                    m->fp.loose[i].tip = a;
                    m->fp.loose[i].ended = true;
                    m->fp.loose[i].tail = b;
                    m->fp.loose[i].tube = c;
                    break;
                }
            }
        } else if (!strcmp(word, "left") && sscanf(line, "%*s %*s %*c %lf %63s", &a, spool) == 2) {
            /* the same spool as was left there: what is left of it */
            if (!strcmp(spool, n->spool[y])) {
                o->bay[y].left_mm = a < 0 ? 0 : a > o->bay[y].total_mm ? o->bay[y].total_mm : a;
                o->bay[y].percent = (int)(o->bay[y].left_mm * 100 / o->bay[y].total_mm + 0.99);
                if (o->bay[y].left_mm <= 0) {
                    o->bay[y].present = false;  /* it ran out */
                    o->bay[y].reading = 0;
                    o->bay[y].state = OAMS_T_EMPTY;
                }
            }
        } else {
            return false;
        }
    }
    return true;
}

#ifdef CORTEX_BRIDGE_TEST
#include "cortex_bridge_test.c.inc"
#else

/* ---- the USB device ---- */

#include "qemu/bswap.h"
#include "qemu/timer.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/usb/usb.h"
#include "hw/usb/desc.h"

#define TYPE_SCRIBBLER_CORTEX_BRIDGE "scribbler-cortex-bridge"
OBJECT_DECLARE_SIMPLE_TYPE(CortexBridge, SCRIBBLER_CORTEX_BRIDGE)

#define CB_OUT_BUF      16384

enum { CB_STR_MANUFACTURER = 1, CB_STR_PRODUCT, CB_STR_SERIAL };

struct CortexBridge {
    USBDevice dev;
    char *units, *manufacturer, *bays_file, *tap_file;           /* (its serial number: USB's own serial=) */
    uint32_t split_tube, buf_tube;      /* mm: the splitter to Bambu's buffer, the buffer to the head */
    char *feed_link, *store_file;
    CbMux mux;
    QEMUTimer *timer;                   /* the bridge's own: the roster's repeats */
    QEMUTimer *world_timer;             /* the filament's motion */
    char stored[4096];                  /* what the store has */
    int64_t stored_at;                  /* when it was written */
    QEMUTimer *node_timer[CB_NODES];
    uint8_t coding[7];
    uint8_t out[CB_OUT_BUF];            /* for the IN pipe */
    int out_head, out_n;
    FILE *tap;
};

#define CB_BULK(addr) { .bEndpointAddress = (addr), .bmAttributes = USB_ENDPOINT_XFER_BULK, .wMaxPacketSize = 64 }

static const USBDescIface cb_ifaces[] = {
    { .bInterfaceNumber = 0, .bNumEndpoints = 1, .bInterfaceClass = 0x02, .bInterfaceSubClass = 0x02, .bInterfaceProtocol = 0x01,
      .ndesc = 4, .descs = (USBDescOther[]) {
          { .data = (uint8_t[]) { 5, 0x24, 0x00, 0x10, 0x01 } },        /* header: CDC 1.10 */
          { .data = (uint8_t[]) { 5, 0x24, 0x01, 0x00, 0x01 } },        /* call management: none; data interface 1 */
          { .data = (uint8_t[]) { 4, 0x24, 0x02, 0x02 } },              /* ACM: line coding and control lines */
          { .data = (uint8_t[]) { 5, 0x24, 0x06, 0x00, 0x01 } },        /* union: 0 controls 1 */
      },
      .eps = (USBDescEndpoint[]) { { .bEndpointAddress = USB_DIR_IN | 2, .bmAttributes = USB_ENDPOINT_XFER_INT, .wMaxPacketSize = 16,
                                     .bInterval = 16 } } },
    { .bInterfaceNumber = 1, .bNumEndpoints = 2, .bInterfaceClass = 0x0a,
      .eps = (USBDescEndpoint[]) { CB_BULK(USB_DIR_IN | 1), CB_BULK(USB_DIR_OUT | 1) } },
};

static const USBDescDevice cb_full = {
    .bcdUSB = 0x0200, .bDeviceClass = 0x02, .bMaxPacketSize0 = 64,
    .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) { { .bNumInterfaces = 2, .bConfigurationValue = 1, .bmAttributes = USB_CFG_ATT_ONE, .bMaxPower = 50,
                                   .nif = 2, .ifs = cb_ifaces } },
};

static const USBDescStrings cb_strings = {
    [CB_STR_MANUFACTURER] = "OpenAMS", [CB_STR_PRODUCT] = "Cortex Bridge", [CB_STR_SERIAL] = "CB000000000000",
};

static const USBDesc cb_desc = {
    .id = { .idVendor = 0x1a86, .idProduct = 0xfe11, .bcdDevice = 0x0100, .iManufacturer = CB_STR_MANUFACTURER,
            .iProduct = CB_STR_PRODUCT, .iSerialNumber = CB_STR_SERIAL },
    .full = &cb_full,
    .str = cb_strings,
};

static void G_GNUC_PRINTF(2, 3) cb_tap(CortexBridge *s, const char *fmt, ...)
{
    va_list ap;

    if (!s->tap) {
        return;
    }
    fprintf(s->tap, "%.6f ", qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1e9);
    va_start(ap, fmt);
    vfprintf(s->tap, fmt, ap);
    va_end(ap);
    fputc('\n', s->tap);
    fflush(s->tap);
}

static void cb_tap_bytes(CortexBridge *s, char dir, const uint8_t *b, int len)
{
    int i;

    if (!s->tap) {
        return;
    }
    fprintf(s->tap, "%.6f %c", qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1e9, dir);
    for (i = 0; i < len; i++) {
        fprintf(s->tap, " %02x", b[i]);
    }
    fputc('\n', s->tap);
    fflush(s->tap);
}

static void cb_dev_note(void *opaque, const char *text)
{
    CortexBridge *s = opaque;

    cb_tap(s, "# %s", text);
}

static void cb_dev_send(void *opaque, const uint8_t *buf, int len)
{
    CortexBridge *s = opaque;
    int i;

    cb_tap_bytes(s, '<', buf, len);
    if (CB_OUT_BUF - s->out_n < len) {
        s->mux.dropped++;
        return;
    }
    for (i = 0; i < len; i++) {
        s->out[(s->out_head + s->out_n++) % CB_OUT_BUF] = buf[i];
    }
    usb_wakeup(usb_ep_get(&s->dev, USB_TOKEN_IN, 1), 0);
}

static void cb_dev_wake(void *opaque, int node, int64_t at)
{
    CortexBridge *s = opaque;

    if (at == INT64_MAX) {
        timer_del(s->node_timer[node]);
    } else {
        timer_mod(s->node_timer[node], at);
    }
}

/* how the units stand, written down when it has changed and nothing moves */
static void cb_store(CortexBridge *s)
{
    char text[sizeof(s->stored)];

    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    /* (at most every 2 s: while printing, what is left on the spool changes all the time) */
    if (s->store_file && *s->store_file && now - s->stored_at >= 2000000000LL && cb_save(&s->mux, text, sizeof(text)) &&
        strcmp(text, s->stored)) {
        if (g_file_set_contents(s->store_file, text, -1, NULL)) {
            strcpy(s->stored, text);
            s->stored_at = now;
        }
    }
}

static void cb_dev_world(void *opaque, int64_t at)
{
    CortexBridge *s = opaque;

    if (at == INT64_MAX) {
        timer_del(s->world_timer);
    } else if (!timer_pending(s->world_timer) || timer_expire_time_ns(s->world_timer) > at) {
        timer_mod(s->world_timer, at);
    }
}

static void cb_world_timer(void *opaque)
{
    CortexBridge *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), next;

    cb_world(&s->mux, now);
    cb_store(s);
    next = cb_world_next(&s->mux, now);
    if (next != INT64_MAX) {
        timer_mod(s->world_timer, next);
    }
}

static void cb_node_timer(void *opaque)
{
    CbNode *n = opaque;

    cb_node_run(n, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

static void cb_timer(void *opaque)
{
    CortexBridge *s = opaque;
    int64_t next = cb_tick(&s->mux, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));

    if (next != INT64_MAX) {
        timer_mod(s->timer, next);
    }
}

static void cb_handle_control(USBDevice *dev, USBPacket *p, int request, int value, int index, int length, uint8_t *data)
{
    CortexBridge *s = SCRIBBLER_CORTEX_BRIDGE(dev);
    int type = request >> 8;

    if (usb_desc_handle_control(dev, p, request, value, index, length, data) >= 0) {
        return;
    }
    if ((type & 0x60) != 0x20) {
        p->status = USB_RET_STALL;
        return;
    }
    switch (request & 0xff) {
    case 0x20:                          /* SET_LINE_CODING: the rate means nothing on CDC-ACM; 1200 is the update "touch" */
        if (length >= 7) {
            memcpy(s->coding, data, 7);
            if (ldl_le_p(data) == 1200) {
                cb_tap(s, "# a 1200-baud touch (update mode asked for): this bridge has no update receiver, it goes on as it is");
            }
        }
        return;
    case 0x21:                          /* GET_LINE_CODING */
        memcpy(data, s->coding, MIN(length, 7));
        p->actual_length = MIN(length, 7);
        return;
    case 0x22: {                        /* SET_CONTROL_LINE_STATE: DTR is bit 0 */
        bool dtr = value & 1;
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        if (dtr != s->mux.session) {
            cb_tap(s, "# DTR %s", dtr ? "raised: a session" : "lowered: the session ends");
            if (!dtr) {
                s->out_n = 0;           /* what was queued for the host is the old session's */
            }
            cb_dtr(&s->mux, dtr, now);
            cb_timer(s);
        }
        return;
    }
    case 0x23:                          /* SEND_BREAK */
        return;
    }
    p->status = USB_RET_STALL;
}

static void cb_handle_data(USBDevice *dev, USBPacket *p)
{
    CortexBridge *s = SCRIBBLER_CORTEX_BRIDGE(dev);

    if (p->pid == USB_TOKEN_OUT && p->ep->nr == 1) {
        uint8_t buf[512];
        int n = MIN(p->iov.size, sizeof(buf));

        usb_packet_copy(p, buf, n);
        cb_tap_bytes(s, '>', buf, n);
        cb_rx(&s->mux, buf, n, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        cb_timer(s);
        return;
    }
    if (p->pid == USB_TOKEN_IN && p->ep->nr == 1) {
        uint8_t buf[64];
        int n = MIN(MIN((int)p->iov.size, 64), s->out_n), i;

        if (n <= 0) {
            p->status = USB_RET_NAK;
            return;
        }
        for (i = 0; i < n; i++) {
            buf[i] = s->out[s->out_head];
            s->out_head = (s->out_head + 1) % CB_OUT_BUF;
            s->out_n--;
        }
        usb_packet_copy(p, buf, n);
        return;
    }
    if (p->pid == USB_TOKEN_IN) {
        p->status = USB_RET_NAK;        /* the notification pipe: nothing changes */
        return;
    }
    p->status = USB_RET_STALL;
}

static void cb_handle_reset(USBDevice *dev)
{
    CortexBridge *s = SCRIBBLER_CORTEX_BRIDGE(dev);

    s->out_n = 0;
    memset(s->coding, 0, sizeof(s->coding));
    stl_le_p(s->coding, 115200);
    s->coding[6] = 8;
    cb_dtr(&s->mux, false, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

/* the bays as the printer was left (bays=FILE): "ams1a pla/E53935/80/bambu:GFA00" a line */
static void cb_read_bays(CortexBridge *s)
{
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;
    int i;

    if (!s->bays_file || !*s->bays_file || !g_file_get_contents(s->bays_file, &text, NULL, NULL)) {
        return;
    }
    lines = g_strsplit(text, "\n", -1);
    for (i = 0; lines[i]; i++) {
        g_auto(GStrv) w = g_strsplit_set(g_strstrip(lines[i]), " \t", 2);
        char word[128], why[160];

        if (!w[0] || !*w[0] || w[0][0] == '#' || !w[1]) {
            continue;
        }
        snprintf(word, sizeof(word), "%s=%s", w[0], g_strstrip(w[1]));
        if (!cb_control(&s->mux, word, why, sizeof(why))) {
            warn_report("cortex bridge: %s: %s", s->bays_file, why);
        }
    }
}

static void cb_set_control(Object *obj, const char *value, Error **errp)
{
    CortexBridge *s = SCRIBBLER_CORTEX_BRIDGE(obj);
    g_auto(GStrv) words = g_strsplit_set(value, " ,", -1);
    int i;

    s->mux.now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    for (i = 0; words[i]; i++) {
        char why[160];

        if (!*words[i]) {
            continue;
        }
        if (!cb_control(&s->mux, words[i], why, sizeof(why))) {
            error_setg(errp, "%s", why);
            return;
        }
        cb_tap(s, "# control %s", words[i]);
    }
}

static char *cb_get_status(Object *obj, Error **errp)
{
    CortexBridge *s = SCRIBBLER_CORTEX_BRIDGE(obj);
    GString *j = g_string_new("");
    int i, b;

    g_string_append_printf(j, "{\"serial\": \"%s\", \"manufacturer\": \"%s\", \"usb\": %s, \"power\": %s, \"session\": %s, \"spoke\": %s, "
                              "\"generation\": %u, \"messages_in\": %" PRIu64 ", \"messages_out\": %" PRIu64 ", \"dropped\": %" PRIu64
                              ", \"refused\": %" PRIu64,
                           s->dev.serial, s->manufacturer ? s->manufacturer : "OpenAMS", s->dev.attached ? "true" : "false",
                           s->mux.power ? "true" : "false", s->mux.session ? "true" : "false", s->mux.spoke ? "true" : "false",
                           s->mux.generation, s->mux.messages_in, s->mux.messages_out, s->mux.dropped, s->mux.refused);
    cb_world(&s->mux, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    g_string_append_printf(j, ", \"buffer\": %.3f, \"at_head\": %d, \"cuts\": %u, \"head\": %s, \"loose\": [",
                           cb_fps(&s->mux), cb_at_head(&s->mux), s->mux.cut, s->mux.link ? "true" : "false");
    for (i = 0, b = 0; i < FP_LOOSE; i++) {
        const FpFil *f = &s->mux.fp.loose[i];

        if (f->out >= 0) {
            g_string_append_printf(j, "%s{\"unit\": %d, \"bay\": %d, \"tip\": %.1f, \"tail\": %.1f}", b++ ? ", " : "", f->unit, f->out, f->tip,
                                   f->tail);
        }
    }
    g_string_append(j, "], \"units\": [");
    for (i = 0; i < s->mux.n; i++) {
        CbNode *n = &s->mux.node[i];
        KsOams *o = KS_OAMS(n->k);

        g_string_append_printf(j, "%s{\"name\": \"%s\", \"model\": \"%s\", \"uid\": \"%02x%02x%02x%02x%02x%02x\", \"powered\": %s, "
                                  "\"online\": %s, \"configured\": %s, \"shutdown\": %s, \"armed\": %s, \"error\": \"%s\", "
                                  "\"loaded\": %d, \"op\": %d, \"follower\": %s, \"motor\": %.0f, \"odometer\": %.1f, \"out\": %d, "
                                  "\"tip\": %.1f, \"ended\": %s, \"tail\": %.1f, \"tube\": %.0f, \"frames_in\": %" PRIu64 ", \"frames_out\": %" PRIu64
                                  ", \"motion\": %d, \"motion_fault\": %d, \"temp\": %.1f, \"rh\": %.1f, \"ah\": %.2f, \"room_c\": %.1f, "
                                  "\"room_rh\": %.0f, \"dryer\": {\"has\": %s, \"state\": %d, \"fault\": %d, \"target\": %.1f, \"heater\": %.1f, "
                                  "\"power\": %.2f, \"left_s\": %u, \"vent\": %d, \"fan_rpm\": %d, \"door_closed\": %s, \"rotate\": %s}"
                                  ", \"bays\": [",
                               i ? ", " : "", n->name, n->model, n->uid[0], n->uid[1], n->uid[2], n->uid[3], n->uid[4], n->uid[5],
                               n->powered ? "true" : "false", n->online ? "true" : "false", n->k->configured ? "true" : "false",
                               n->k->shutdown ? "true" : "false", o->armed ? "true" : "false", n->k->error, o->loaded,
                               o->op, o->follower ? "true" : "false", o->motor, o->odo, o->fil.out, o->fil.tip,
                               o->fil.ended ? "true" : "false", o->fil.tail, fp_tube(&s->mux.fp, &o->fil), n->frames_in, n->frames_out,
                               ks_oams_motion_state(o), o->motion_fault, o->chamber_c, ks_oams_rh(o), o->ah, o->room_c, o->room_rh,
                               ks_oams_dryer(o) ? "true" : "false", o->dryer_state, o->dryer_fault, o->dryer_target / 100.0, o->heater_c,
                               o->heater_p, o->dryer_left_s, o->vent,
                               o->dryer_state != OAMS_D_OFF && o->dryer_state != OAMS_D_FAULT && !o->fan_stalled ? 2400 : 0,
                               o->door_closed ? "true" : "false", o->rotate ? "true" : "false");
        for (b = 0; b < o->bays; b++) {
            KsOamsBay *y = &o->bay[b];

            g_string_append_printf(j, "%s{\"present\": %s, \"tag\": %d, \"state\": %d, \"material\": \"%s\", \"code\": \"%s\", "
                                      "\"rgba\": \"%08x\", \"percent\": %d, \"left_mm\": %.0f, \"jam\": %s, \"clog\": %s, \"reading\": %s, "
                                      "\"nozzle\": [%u, %u]}",
                                   b ? ", " : "", y->present ? "true" : "false", y->tag, y->state, y->spool.material,
                                   y->spool.code, y->spool.rgba, y->percent, y->left_mm, y->jam ? "true" : "false", y->clog ? "true" : "false",
                                   y->reading > 0 ? "true" : "false", y->spool.nozzle_min, y->spool.nozzle_max);
        }
        g_string_append(j, "]}");
    }
    g_string_append(j, "]}");
    return g_string_free(j, false);
}

static void cb_realize(USBDevice *dev, Error **errp)
{
    CortexBridge *s = SCRIBBLER_CORTEX_BRIDGE(dev);
    g_auto(GStrv) units = NULL;
    int i;

    if (!dev->serial || strlen(dev->serial) != 14 || strncmp(dev->serial, "CB", 2)) {
        error_setg(errp, "serial: CB and 12 hexadecimal digits");
        return;
    }
    memset(&s->mux, 0, sizeof(s->mux));
    cb_init(&s->mux);
    s->mux.opaque = s;
    s->mux.send = cb_dev_send;
    s->mux.wake = cb_dev_wake;
    s->mux.note = cb_dev_note;
    cb_tubes(&s->mux, s->split_tube, s->buf_tube);
    units = g_strsplit(s->units ? s->units : "", ":", -1);
    for (i = 0; units[i] && *units[i]; i++) {
        char why[200];

        if (i >= CB_NODES) {
            error_setg(errp, "units: a Cortex Bridge takes up to %d AMS units", CB_NODES);
            return;
        }
        if (!cb_unit_word(&s->mux, i, units[i], why, sizeof(why))) {
            error_setg(errp, "units: %s", why);
            return;
        }
        s->mux.n = i + 1;
    }
    if (s->tap_file && *s->tap_file) {
        s->tap = fopen(s->tap_file, "a");
    }
    dev->usb_desc = &cb_desc;
    usb_desc_init(dev);
    usb_desc_set_string(dev, CB_STR_MANUFACTURER, s->manufacturer ? s->manufacturer : "OpenAMS");
    usb_desc_set_string(dev, CB_STR_SERIAL, dev->serial);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cb_timer, s);
    for (i = 0; i < CB_NODES; i++) {
        s->node_timer[i] = timer_new_ns(QEMU_CLOCK_VIRTUAL, cb_node_timer, &s->mux.node[i]);
    }
    s->mux.world = cb_dev_world;
    s->world_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cb_world_timer, s);
    if (s->feed_link && *s->feed_link) {
        /* the head the units feed: its extruder, its cutter, its filament sensor (printer_boards.c feed_tick()) */
        g_autofree char *path = g_strdup_printf("%s0", s->feed_link);

        s->mux.link = cpu_clock_share_file(path, sizeof(CfsLink));
        if (!s->mux.link) {
            warn_report("cortex bridge: cannot share %s: the filament reaches no head", path);
        }
    }
    cb_start(&s->mux, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    cb_read_bays(s);
    if (s->store_file && *s->store_file) {
        g_autofree char *text = NULL;

        if (g_file_get_contents(s->store_file, &text, NULL, NULL)) {
            g_auto(GStrv) lines = g_strsplit(text, "\n", -1);

            for (i = 0; lines[i]; i++) {
                if (*g_strstrip(lines[i]) && !cb_restore(&s->mux, lines[i])) {
                    warn_report("cortex bridge: %s: \"%s\" not understood (or of a unit no longer there)", s->store_file, lines[i]);
                }
            }
            snprintf(s->stored, sizeof(s->stored), "%s", text);
        }
    }
    timer_mod(s->world_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + CB_LOOK_NS);
    cb_handle_reset(dev);
    cb_tap(s, "# plugged in: Cortex Bridge 1a86:fe11, %s, serial %s, %d AMS", s->manufacturer ? s->manufacturer : "OpenAMS", dev->serial,
           s->mux.n);
}

static void cb_unrealize(USBDevice *dev)
{
    CortexBridge *s = SCRIBBLER_CORTEX_BRIDGE(dev);
    int i;

    cb_tap(s, "# pulled out");
    s->stored_at = 0;                   /* (how the units stand, kept for the next time it is plugged in) */
    cb_store(s);
    timer_free(s->timer);
    timer_free(s->world_timer);
    for (i = 0; i < CB_NODES; i++) {
        timer_free(s->node_timer[i]);
        if (s->mux.node[i].k) {
            ksim_free(s->mux.node[i].k);
            free(s->mux.node[i].blob);
        }
    }
    if (s->tap) {
        fclose(s->tap);
        s->tap = NULL;
    }
}

static const Property cb_properties[] = {
    DEFINE_PROP_STRING("units", CortexBridge, units),
    DEFINE_PROP_STRING("manufacturer", CortexBridge, manufacturer),
    DEFINE_PROP_STRING("bays", CortexBridge, bays_file),
    DEFINE_PROP_STRING("tap", CortexBridge, tap_file),
    DEFINE_PROP_STRING("feed-link", CortexBridge, feed_link),
    DEFINE_PROP_STRING("store", CortexBridge, store_file),
    DEFINE_PROP_UINT32("split-tube", CortexBridge, split_tube, 150),
    DEFINE_PROP_UINT32("buffer-tube", CortexBridge, buf_tube, 450),
};

static void cb_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    USBDeviceClass *uc = USB_DEVICE_CLASS(oc);

    uc->realize = cb_realize;
    uc->unrealize = cb_unrealize;
    uc->product_desc = "Cortex Bridge (OpenAMS)";
    uc->handle_reset = cb_handle_reset;
    uc->handle_control = cb_handle_control;
    uc->handle_data = cb_handle_data;
    dc->desc = "OpenAMS's Cortex Bridge, lab firmware, with up to four Bambu Lab AMS units behind it";
    dc->hotpluggable = true;
    set_bit(DEVICE_CATEGORY_USB, dc->categories);
    device_class_set_props(dc, cb_properties);
    object_class_property_add_str(oc, "control", NULL, cb_set_control);
    object_class_property_add_str(oc, "status", cb_get_status, NULL);
}

static const TypeInfo cb_type_info = {
    .name = TYPE_SCRIBBLER_CORTEX_BRIDGE,
    .parent = TYPE_USB_DEVICE,
    .instance_size = sizeof(CortexBridge),
    .class_init = cb_class_init,
};

static void cb_register_types(void)
{
    type_register_static(&cb_type_info);
}

type_init(cb_register_types)

#endif  /* CORTEX_BRIDGE_TEST */
