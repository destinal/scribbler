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

enum { CB_ROSTER = 1, CB_HOST_DATA = 2, CB_NODE_DATA = 3, CB_LAST_TYPE = 15 };

typedef struct CbMux CbMux;

typedef struct CbNode {
    CbMux *mux;
    int index;
    char model[8];                      /* "ams1", "ams2", "ams_ht" */
    char name[16];                      /* "ams1" ...: its place in the chain, as scribbler names it */
    uint8_t uid[CB_UID], identity[12];
    bool powered;                       /* in the chain with power: listed in the roster */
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
    uint64_t messages_in, messages_out, dropped, refused;
    /* the device around it */
    void *opaque;
    void (*send)(void *opaque, const uint8_t *buf, int len);      /* bytes to the host */
    void (*wake)(void *opaque, int node, int64_t at);             /* run the node's engine at this time (INT64_MAX: nothing waits) */
    void (*note)(void *opaque, const char *text);                 /* for the log */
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

/* the roster: every unit the bridge serves (a powered one in the chain), online or restarting */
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

        if (m->power && n->powered) {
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
    if (n->back_at && now >= n->back_at) {
        cb_node_start(n);
        cb_roster_changed(m);
        return;
    }
    if (n->back_at) {
        m->wake(m->opaque, n->index, n->back_at);
        return;
    }
    if (n->powered && m->power && n->online) {
        ksim_run(n->k, cb_clock(n, now));
        cb_flush(n);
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
    n->powered = true;
    if (index >= m->n) {
        m->n = index + 1;
    }
    return true;
}

static void cb_node_power(CbNode *n, bool on)
{
    if (on == n->powered) {
        return;
    }
    n->powered = on;
    n->online = false;
    n->out_len = n->credits = 0;
    if (on && n->mux->power) {
        cb_node_start(n);
    }
}

/* the bridge's 24 V: every unit loses power, or has it back */
static void cb_power(CbMux *m, bool on)
{
    int i;

    if (on == m->power) {
        return;
    }
    m->power = on;
    for (i = 0; i < m->n; i++) {
        CbNode *n = &m->node[i];

        n->online = false;
        n->out_len = n->credits = 0;
        if (on && n->powered) {
            cb_node_start(n);
        }
    }
    cb_roster_changed(m);
}

/* a unit's 6-pin cable: it and every unit behind it in the chain lose power (or have it back) */
static void cb_chain(CbMux *m, int index, bool on)
{
    int i;

    for (i = index; i < m->n; i++) {
        cb_node_power(&m->node[i], on);
    }
    cb_roster_changed(m);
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
    if (!n || !n->powered || !m->power || !n->online) {
        m->dropped++;                   /* for a unit that is not there: lost, as on the unit's bus */
        return;
    }
    n->frames_in++;
    n->credits++;
    ksim_rx(n->k, p + CB_UID, flen, cb_clock(n, m->now));
    cb_flush(n);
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
}

static void cb_start(CbMux *m, int64_t now)
{
    int i;

    m->now = now;
    for (i = 0; i < m->n; i++) {
        if (m->node[i].powered) {
            cb_node_start(&m->node[i]);
        }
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
    if (!strcmp(word, "none") || !strcmp(word, "empty")) {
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

/*
 * One word of the person at the printer: "ams1a=SPOOL" (a spool in bay a of the first AMS; "none"),
 * "ams1a=out" / "=in" (its filament pulled out of the inlet, put back), "ams1a_tag=unreadable" / "=ok",
 * "ams2=off" / "=on" (its cable: it and those behind it), "bridge=off" / "=on" (the 24 V).
 * False with why: not one of them.
 */
static bool cb_control(CbMux *m, const char *word, char *why, size_t why_len)
{
    const char *eq = strchr(word, '=');
    char key[32];
    int u = -1, b = -1;
    CbNode *n;

    if (!eq || eq - word >= (int)sizeof(key)) {
        snprintf(why, why_len, "\"%s\"? amsNx=SPOOL|none|out|in, amsNx_tag=unreadable|ok, amsN=off|on, bridge=off|on", word);
        return false;
    }
    snprintf(key, sizeof(key), "%.*s", (int)(eq - word), word);
    eq++;
    if (!strcmp(key, "bridge")) {
        if (strcmp(eq, "off") && strcmp(eq, "on")) {
            snprintf(why, why_len, "bridge=off or bridge=on");
            return false;
        }
        cb_power(m, !strcmp(eq, "on"));
        return true;
    }
    if (strncmp(key, "ams", 3) || key[3] < '1' || key[3] > '4') {
        snprintf(why, why_len, "\"%s\"? amsNx=..., amsN=off|on or bridge=off|on", key);
        return false;
    }
    u = key[3] - '1';
    if (u >= m->n) {
        snprintf(why, why_len, "there is no ams%d (the bridge has %d)", u + 1, m->n);
        return false;
    }
    n = &m->node[u];
    if (!key[4]) {
        if (strcmp(eq, "off") && strcmp(eq, "on")) {
            snprintf(why, why_len, "%s=off or %s=on", key, key);
            return false;
        }
        cb_chain(m, u, !strcmp(eq, "on"));
        return true;
    }
    b = key[4] - 'a';
    if (b < 0 || b >= KS_OAMS(n->k)->bays) {
        snprintf(why, why_len, "%s has bays a to %c", n->name, 'a' + KS_OAMS(n->k)->bays - 1);
        return false;
    }
    {
        KsOamsBay *y = &KS_OAMS(n->k)->bay[b];

        if (!strcmp(key + 5, "_tag")) {
            if (strcmp(eq, "unreadable") && strcmp(eq, "ok")) {
                snprintf(why, why_len, "%s=unreadable or %s=ok", key, key);
                return false;
            }
            if (y->tag) {
                ks_oams_set_bay(n->k, b, y->present, !strcmp(eq, "unreadable") ? 2 : 1, NULL, y->percent);
            }
        } else if (key[5]) {
            snprintf(why, why_len, "\"%s\"? a bay is %.5s", key, key);
            return false;
        } else if (!strcmp(eq, "out") || !strcmp(eq, "in")) {
            ks_oams_set_bay(n->k, b, !strcmp(eq, "in"), y->tag, NULL, y->percent);
        } else {
            bool present;
            int tag, percent;
            KsOamsTag t;

            if (!cb_spool(eq, &present, &tag, &t, &percent, why, why_len)) {
                return false;
            }
            ks_oams_set_bay(n->k, b, present, tag, &t, percent);
        }
    }
    cb_flush(n);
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
    CbMux mux;
    QEMUTimer *timer;                   /* the bridge's own: the roster's repeats */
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
                              ", \"refused\": %" PRIu64 ", \"units\": [",
                           s->dev.serial, s->manufacturer ? s->manufacturer : "OpenAMS", s->dev.attached ? "true" : "false",
                           s->mux.power ? "true" : "false", s->mux.session ? "true" : "false", s->mux.spoke ? "true" : "false",
                           s->mux.generation, s->mux.messages_in, s->mux.messages_out, s->mux.dropped, s->mux.refused);
    for (i = 0; i < s->mux.n; i++) {
        CbNode *n = &s->mux.node[i];
        KsOams *o = KS_OAMS(n->k);

        g_string_append_printf(j, "%s{\"name\": \"%s\", \"model\": \"%s\", \"uid\": \"%02x%02x%02x%02x%02x%02x\", \"powered\": %s, "
                                  "\"online\": %s, \"configured\": %s, \"shutdown\": %s, \"armed\": %s, \"error\": \"%s\", "
                                  "\"loaded\": %d, \"op\": %d, \"frames_in\": %" PRIu64 ", \"frames_out\": %" PRIu64 ", \"bays\": [",
                               i ? ", " : "", n->name, n->model, n->uid[0], n->uid[1], n->uid[2], n->uid[3], n->uid[4], n->uid[5],
                               n->powered ? "true" : "false", n->online ? "true" : "false", n->k->configured ? "true" : "false",
                               n->k->shutdown ? "true" : "false", o->armed ? "true" : "false", n->k->error, o->loaded,
                               o->op, n->frames_in, n->frames_out);
        for (b = 0; b < o->bays; b++) {
            KsOamsBay *y = &o->bay[b];

            g_string_append_printf(j, "%s{\"present\": %s, \"tag\": %d, \"state\": %d, \"material\": \"%s\", \"code\": \"%s\", "
                                      "\"rgba\": \"%08x\", \"percent\": %d}",
                                   b ? ", " : "", y->present ? "true" : "false", y->tag, y->state, y->spool.material,
                                   y->spool.code, y->spool.rgba, y->percent);
        }
        g_string_append(j, "]}");
    }
    g_string_append(j, "]}");
    return g_string_free(j, false);
}

static bool cb_hex(const char *text, uint8_t *out, int n)
{
    int i;

    if (strlen(text) != (size_t)n * 2) {
        return false;
    }
    for (i = 0; i < n; i++) {
        char two[3] = { text[2 * i], text[2 * i + 1], 0 };

        if (!g_ascii_isxdigit(two[0]) || !g_ascii_isxdigit(two[1])) {
            return false;
        }
        out[i] = strtoul(two, NULL, 16);
    }
    return true;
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
    units = g_strsplit(s->units ? s->units : "", ":", -1);
    for (i = 0; units[i] && *units[i]; i++) {
        g_auto(GStrv) f = g_strsplit(units[i], "/", -1);
        uint8_t uid[CB_UID], identity[12];

        if (i >= CB_NODES) {
            error_setg(errp, "units: a Cortex Bridge takes up to %d AMS units", CB_NODES);
            return;
        }
        if (g_strv_length(f) != 3 || !cb_hex(f[1], uid, CB_UID) || !cb_hex(f[2], identity, 12)) {
            error_setg(errp, "units: MODEL/UID/IDENTITY:... (ams1, ams2 or ams_ht; 12 and 24 hexadecimal digits), not \"%s\"", units[i]);
            return;
        }
        if (!cb_node_make(&s->mux, i, f[0], uid, identity)) {
            error_setg(errp, "units: no AMS model \"%s\" (ams1, ams2 or ams_ht)", f[0]);
            return;
        }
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
    cb_start(&s->mux, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    cb_read_bays(s);
    cb_handle_reset(dev);
    cb_tap(s, "# plugged in: Cortex Bridge 1a86:fe11, %s, serial %s, %d AMS", s->manufacturer ? s->manufacturer : "OpenAMS", dev->serial,
           s->mux.n);
}

static void cb_unrealize(USBDevice *dev)
{
    CortexBridge *s = SCRIBBLER_CORTEX_BRIDGE(dev);
    int i;

    cb_tap(s, "# pulled out");
    timer_free(s->timer);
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
