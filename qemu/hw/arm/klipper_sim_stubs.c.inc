/*
 * Declarative stubs for a simulated chip (klipper_sim.c.inc): commands that need no model
 * written in C, said in a JSON file beside the firmware's dictionary - "this command is
 * taken and nothing happens", or "this command is answered with that response, these
 * values in its fields".  A stub fills in only a command that no registered family has; a
 * command with neither still stops the chip with the error that names it.
 *
 *     {
 *       "family": "a name, for the log",
 *       "commands": {
 *         "config_thing": "ack",
 *         "query_thing": { "respond": "thing_state",
 *                          "values": { "oid": "$oid", "value": 7, "clock": "$clock", "data": "0a0b0c" } },
 *         "thing_status": { "respond": "thing_status", "in_shutdown": true }
 *       }
 *     }
 *
 * A command is named without its arguments.  A response's field is given a number, "$name"
 * (the command's argument of that name; for an argument of bytes, the bytes), "$clock" (the
 * chip's clock, its low 32 bits) or a string of hexadecimal digits (bytes: for a %*s field;
 * one such field a response).  A field not given is 0, or no bytes.  "in_shutdown": the
 * command is also taken while the chip is shut down.
 *
 * The stub's handler, ks_stub_run(), is bound to the command's number like any family's.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define KS_STUBS_MAX    64
#define KS_STUB_VALUES  16
#define KS_STUB_BYTES   48

enum { KSV_NUMBER, KSV_ARG, KSV_CLOCK, KSV_BYTES };

typedef struct KsStubValue {
    char field[KS_NAME];                /* the response's field */
    int kind;
    int64_t number;
    char arg_name[KS_NAME];
    int arg;                            /* the command's argument, in its order on the line; -1: it has none of that name */
    uint8_t bytes[KS_STUB_BYTES];
    int nbytes;
} KsStubValue;

typedef struct KsStub {
    char name[KS_NAME];
    bool in_shutdown;
    char respond[KS_NAME];              /* "": taken, and nothing sent */
    KsStubValue value[KS_STUB_VALUES];
    int nvalues;
    /* from the chip's dictionary */
    char arg_type[KS_ARGS];             /* the command's arguments: 'v' or 's' */
    KsRspSlot rsp;                      /* the response; from[]: each argument on the line - which value (-1: none) */
} KsStub;

typedef struct KsStubs {
    char family[48];
    KsStub stub[KS_STUBS_MAX];
    int n;
    char error[200];                    /* what is wrong with the file ("": nothing) */
} KsStubs;

static KsStub *ks_stub_find(KsStubs *s, const char *name, size_t len)
{
    int i;

    for (i = 0; s && i < s->n; i++) {
        if (strlen(s->stub[i].name) == len && !strncmp(s->stub[i].name, name, len)) {
            return &s->stub[i];
        }
    }
    return NULL;
}

static void ks_stubs_bad(KsStubs *s, const char *fmt, ...)
{
    va_list ap;

    if (!s->error[0]) {
        va_start(ap, fmt);
        vsnprintf(s->error, sizeof(s->error), fmt, ap);
        va_end(ap);
    }
}

static void ks_stubs_leaf(void *ctx, int depth, char key[4][KS_JSON_TEXT], int index, const char *text, bool is_string)
{
    KsStubs *s = ctx;
    KsStub *st;
    size_t len;

    if (depth == 1 && !strcmp(key[0], "family") && is_string) {
        snprintf(s->family, sizeof(s->family), "%s", text);
        return;
    }
    if (depth < 2 || depth > 4 || strcmp(key[0], "commands") || index >= 0) {
        ks_stubs_bad(s, "\"%s\": not something a stubs file has", key[0]);
        return;
    }
    len = strcspn(key[1], " ");
    st = ks_stub_find(s, key[1], len);
    if (!st) {
        if (s->n == KS_STUBS_MAX || len >= KS_NAME) {
            ks_stubs_bad(s, "\"%s\": more than %d commands, or too long a name", key[1], KS_STUBS_MAX);
            return;
        }
        st = &s->stub[s->n++];
        snprintf(st->name, sizeof(st->name), "%.*s", (int)len, key[1]);
    }
    if (depth == 2) {
        if (!is_string || strcmp(text, "ack")) {
            ks_stubs_bad(s, "\"%s\": \"ack\", or an object with \"respond\"", st->name);
        }
    } else if (depth == 3 && !strcmp(key[2], "respond") && is_string) {
        snprintf(st->respond, sizeof(st->respond), "%s", text);
    } else if (depth == 3 && !strcmp(key[2], "in_shutdown") && !is_string) {
        st->in_shutdown = !strcmp(text, "true");
    } else if (depth == 4 && !strcmp(key[2], "values")) {
        KsStubValue *v;

        if (st->nvalues == KS_STUB_VALUES) {
            ks_stubs_bad(s, "\"%s\": more than %d values", st->name, KS_STUB_VALUES);
            return;
        }
        v = &st->value[st->nvalues++];
        snprintf(v->field, sizeof(v->field), "%s", key[3]);
        v->arg = -1;
        if (!is_string) {
            char *end;

            v->kind = KSV_NUMBER;
            v->number = strtoll(text, &end, 0);
            if (*end) {
                ks_stubs_bad(s, "\"%s\": the value of \"%s\" is not a whole number", st->name, v->field);
            }
        } else if (!strcmp(text, "$clock")) {
            v->kind = KSV_CLOCK;
        } else if (text[0] == '$') {
            v->kind = KSV_ARG;
            snprintf(v->arg_name, sizeof(v->arg_name), "%s", text + 1);
        } else {
            size_t n = strlen(text), i;

            v->kind = KSV_BYTES;
            if (n % 2 || n / 2 > KS_STUB_BYTES || strspn(text, "0123456789abcdefABCDEF") != n) {
                ks_stubs_bad(s, "\"%s\": the value of \"%s\" is not \"$name\", \"$clock\" or up to %d bytes in hexadecimal", st->name, v->field, KS_STUB_BYTES);
                return;
            }
            for (i = 0; i < n / 2; i++) {
                char hex[3] = { text[2 * i], text[2 * i + 1], 0 };

                v->bytes[i] = (uint8_t)strtol(hex, NULL, 16);
            }
            v->nbytes = n / 2;
        }
    } else {
        ks_stubs_bad(s, "\"%s\": \"%s\" is not something a stub has", st->name, key[2]);
    }
}

/* a stubs file's text read; never NULL - its error says what is wrong with it, if anything.  The caller frees it, after the chip. */
static KsStubs *ks_stubs_parse(const char *json, size_t len)
{
    KsStubs *s = calloc(1, sizeof(*s));
    KsJson j = { .p = json, .end = json + len, .leaf = ks_stubs_leaf, .ctx = s };

    ks_json_value(&j, 0, -1);
    if (j.bad) {
        ks_stubs_bad(s, "not JSON");
    }
    return s;
}

/* a command no family has: its stub bound, if the file has one */
static bool ks_stub_bind(KsStubs *s, KsCmdSlot *slot, char names[KS_ARGS][KS_NAME])
{
    KsStub *st = ks_stub_find(s, slot->name, strlen(slot->name));
    int i, j;

    if (!st) {
        return false;
    }
    memcpy(st->arg_type, slot->type, sizeof(st->arg_type));
    for (i = 0; i < slot->nargs; i++) {
        slot->to[i] = i;                /* the handler gets the arguments in the order of the line */
    }
    for (j = 0; j < st->nvalues; j++) {
        if (st->value[j].kind == KSV_ARG) {
            st->value[j].arg = ks_name_index(names, slot->nargs, st->value[j].arg_name);
        }
    }
    slot->fn = ks_stub_run;
    slot->flags = st->in_shutdown ? KS_IN_SHUTDOWN : 0;
    slot->stub = st;
    return true;
}

/* a response of the chip's dictionary, as it is read: the stubs that answer with it learn its number and fields */
static void ks_stubs_response(KsStubs *s, const char *format, int id)
{
    size_t len = strcspn(format, " ");
    int i, j, v;

    for (i = 0; s && i < s->n; i++) {
        KsStub *st = &s->stub[i];
        char names[KS_ARGS][KS_NAME];

        if (strlen(st->respond) != len || strncmp(st->respond, format, len)) {
            continue;
        }
        st->rsp.id = id;
        st->rsp.nargs = ks_format_args(format, names, st->rsp.type);
        st->rsp.have = true;
        for (j = 0; j < st->rsp.nargs; j++) {
            st->rsp.from[j] = -1;
            for (v = 0; v < st->nvalues; v++) {
                if (!strcmp(st->value[v].field, names[j])) {
                    st->rsp.from[j] = v;
                }
            }
        }
    }
}

static void ks_stub_run(KSim *k, const int64_t *a, const uint8_t *data, int dlen)
{
    const KsStub *st = k->cur->stub;
    int64_t v[KS_STUB_VALUES] = { 0 };
    const uint8_t *bytes = NULL;
    int nbytes = 0, i;

    if (!st->respond[0]) {
        return;
    }
    if (!st->rsp.have) {
        snprintf(k->error, sizeof(k->error), "the stub of \"%.40s\": this firmware's dictionary has no \"%.40s\" to answer with", st->name, st->respond);
        ks_say(k, "%s", k->error);
        ks_shutdown(k, "Command request");
        return;
    }
    for (i = 0; i < st->nvalues; i++) {
        const KsStubValue *sv = &st->value[i];

        if (sv->kind == KSV_NUMBER) {
            v[i] = sv->number;
        } else if (sv->kind == KSV_CLOCK) {
            v[i] = (uint32_t)k->now;
        } else if (sv->kind == KSV_BYTES) {
            bytes = sv->bytes;
            v[i] = nbytes = sv->nbytes;
        } else if (sv->arg < 0) {
            snprintf(k->error, sizeof(k->error), "the stub of \"%.40s\": this firmware's command has no argument \"%.40s\"", st->name, sv->arg_name);
            ks_say(k, "%s", k->error);
            ks_shutdown(k, "Command request");
            return;
        } else if (st->arg_type[sv->arg] == 's') {
            bytes = data;
            v[i] = nbytes = dlen;
        } else {
            v[i] = a[sv->arg];
        }
    }
    ks_send_slot(k, &st->rsp, v, bytes, nbytes);
}
