/*
 * TJC X2 panel, simulated: the compiled event code and the line. Included by tjc_x2_sim.c.inc. Written from our own
 * specification of the panel's behaviour (see tjc_x2_sim.c.inc); nothing of TJC's is in it.
 *
 * One interpreter serves both: a compiled statement is the text of an instruction in which the instruction's name is
 * a 3-byte token (09, index, table) and some names and numbers are 5-byte tokens (01 attribute, 03 number, 04 system
 * variable, 05 global variable); an instruction from the line is the same text with names. Code runs to the end of
 * its block before the next instruction from the line is taken; timers start only when nothing else is to be done.
 */

#define SIM_OK          (-1)
#define SIM_SILENT      (-2)             /* refused, with no reply at all (`sleep=2`) */

enum { REF_NONE, REF_ATT, REF_SYS, REF_GVAR };

/* system variables */
enum {
    SV_DP, SV_DIM, SV_DIMS, SV_BAUD, SV_BAUDS, SV_BKCMD, SV_SENDXY, SV_THSP, SV_USSP, SV_THUP, SV_USUP, SV_SLEEP, SV_WUP,
    SV_RECMOD, SV_RUNMOD, SV_ADDR, SV_SPAX, SV_SPAY, SV_DELAY, SV_RAND, SV_RED, SV_BLUE, SV_GRAY, SV_WHITE, SV_BLACK,
    SV_GREEN, SV_BROWN, SV_YELLOW, SV_ZERO,
};

static const struct {
    const char *name;
    int id;
} sim_sysvars[] = {
    { "dp", SV_DP }, { "dim", SV_DIM }, { "dims", SV_DIMS }, { "baud", SV_BAUD }, { "bauds", SV_BAUDS },
    { "bkcmd", SV_BKCMD }, { "sendxy", SV_SENDXY }, { "thsp", SV_THSP }, { "ussp", SV_USSP }, { "thup", SV_THUP },
    { "usup", SV_USUP }, { "sleep", SV_SLEEP }, { "wup", SV_WUP }, { "recmod", SV_RECMOD }, { "runmod", SV_RUNMOD },
    { "addr", SV_ADDR }, { "spax", SV_SPAX }, { "spay", SV_SPAY }, { "delay", SV_DELAY }, { "rand", SV_RAND },
    { "RED", SV_RED }, { "BLUE", SV_BLUE }, { "GRAY", SV_GRAY }, { "WHITE", SV_WHITE }, { "BLACK", SV_BLACK },
    { "GREEN", SV_GREEN }, { "BROWN", SV_BROWN }, { "YELLOW", SV_YELLOW },
    { "volume", SV_ZERO }, { "crcval", SV_ZERO }, { "bcpu", SV_ZERO }, { "portbusy", SV_ZERO },
};

static const uint32_t sim_bauds[] = {
    2400, 4800, 9600, 19200, 31250, 38400, 57600, 115200, 230400, 250000, 256000, 512000, 921600,
};

typedef struct SimVal {
    bool str;
    int32_t n;
    int len;
    uint8_t s[SIM_STRMAX + 1];
} SimVal;

typedef struct SimRef {
    int kind;
    uint32_t desc;                      /* REF_ATT: the descriptor, in the program */
    int sys;
    uint32_t ram;                       /* REF_GVAR */
} SimRef;

/* a piece of statement text */
typedef struct SimSrc {
    const uint8_t *p, *end;
    bool code;                          /* compiled: tokens allowed */
} SimSrc;

/* ---- replies */

static void sim_reply(TjcSim *t, uint8_t code)
{
    uint8_t b[4] = { code, 0xff, 0xff, 0xff };

    if (t->recmod) {
        return;
    }
    if (t->overflow) {
        uint8_t o[4] = { 0x24, 0xff, 0xff, 0xff };

        t->overflow = false;
        sim_out(t, o, 4);
    }
    sim_out(t, b, 4);
}

/* a failure while drawing or in event code: always reported */
static void sim_err_out(TjcSim *t, int code)
{
    sim_reply(t, code);
}

/* ---- the EEPROM and the saved settings, kept in the flash file */

static void sim_eep_load(TjcSim *t)
{
    const uint8_t *f = t->m->flash;

    if (t->eep_loaded) {
        return;
    }
    t->eep_loaded = true;
    for (int k = 0; k < 2; k++) {
        const uint8_t *d = f + SIM_FLASH_EEPROM + 0x10000 * k;

        if (crc_words(0xffffffff, d, 1024) == ldl_le_p(d + 1024)) {
            memcpy(t->eep, d, 1024);
            return;
        }
    }
    memcpy(t->eep, f + SIM_FLASH_EEPROM, 1024);
}

static void sim_flush_eeprom(TjcSim *t)
{
    if (!t->eep_dirty) {
        return;
    }
    t->eep_dirty = false;
    for (int k = 1; k >= 0; k--) {                  /* the other copy first */
        uint8_t *d = t->m->flash + SIM_FLASH_EEPROM + 0x10000 * k;

        memcpy(d, t->eep, 1024);
        stl_le_p(d + 1024, crc_words(0xffffffff, d, 1024));
    }
    tjc_flash_changed(t->m);
}

/* the settings block (tjc_x2.c tjc_settings_block): the saved baud is the word at 0x11 */
static bool sim_settings_ok(const uint8_t *blk)
{
    return crc_words(crc_words(0xffffffff, blk, 0x1fc), (const uint8_t *)"MMDF", 4) == ldl_le_p(blk + 0x1fc);
}

static bool sim_baud_valid(uint32_t b)
{
    for (int i = 0; i < ARRAY_SIZE(sim_bauds); i++) {
        if (sim_bauds[i] == b) {
            return true;
        }
    }
    return false;
}

static uint32_t sim_saved_baud(TjcSim *t)
{
    for (int k = 0; k < 4; k++) {
        const uint8_t *blk = t->m->flash + TJC_FLASH_SETTINGS + (k / 2) * 0x10000 + (k % 2) * 0x800;

        if (sim_settings_ok(blk)) {
            uint32_t b = ldl_le_p(blk + 0x11);

            return sim_baud_valid(b) ? b : 9600;
        }
    }
    return 9600;
}

static void sim_save_baud(TjcSim *t, uint32_t baud)
{
    for (int k = 0; k < 4; k++) {
        uint8_t *blk = t->m->flash + TJC_FLASH_SETTINGS + (k / 2) * 0x10000 + (k % 2) * 0x800;

        if (sim_settings_ok(blk)) {
            stl_le_p(blk + 0x11, baud);
            stl_le_p(blk + 0x1fc, crc_words(crc_words(0xffffffff, blk, 0x1fc), (const uint8_t *)"MMDF", 4));
        }
    }
    tjc_flash_changed(t->m);
}

/* ---- names and values */

static bool sim_is_name_char(uint8_t c)
{
    return g_ascii_isalnum(c) || c == '_';
}

static int sim_sysvar_named(const uint8_t *s, int n)
{
    for (int i = 0; i < ARRAY_SIZE(sim_sysvars); i++) {
        if ((int)strlen(sim_sysvars[i].name) == n && !memcmp(sim_sysvars[i].name, s, n)) {
            return sim_sysvars[i].id;
        }
    }
    return -1;
}

static int sim_sysvar_token(uint8_t tbl, uint8_t idx)
{
    if (tbl == 4) {
        return idx == 0 ? SV_DP : idx == 16 ? SV_DIM : -1;
    }
    if (tbl == 8) {
        return idx == 10 ? SV_BAUDS : idx == 15 ? SV_RECMOD : -1;
    }
    return -1;
}

static int sim_page_named(TjcSim *t, const uint8_t *s, int n)
{
    return sim_table_find(t, t->pnames_at, t->npnames, sim_name_hash(s, n, true));
}

/* a component of the page shown, by name; -1 if none */
static int sim_obj_named(TjcSim *t, const uint8_t *s, int n)
{
    int id = sim_table_find(t, t->names_at, t->nnames, sim_name_hash(s, n, true));

    return id >= 0 && id < (int)t->nobj ? id : -1;
}

/* the descriptor of attribute `att` (a name) of object `id` of page `pg` */
static int sim_att_ref(TjcSim *t, int pg, int id, const uint8_t *att, int alen, SimRef *r)
{
    uint32_t pr = t->pages_at + 16 * pg, rec = t->objs_at + 206 * (sp16(t, pr) + id);
    int k = sim_att_number(t, att, alen);
    uint32_t slot;

    if (k < 0 || id >= (int)sp8(t, pr + 2)) {
        return 0x1a;
    }
    slot = sp16(t, rec + 56 + 2 * k);
    if (slot == 0xffff) {
        return 0x1a;
    }
    r->kind = REF_ATT;
    r->desc = t->cb + sp32(t, pr + 8) + 24 * slot;
    return SIM_OK;
}

/* name[.name[.name]] at s: a reference */
static int sim_name_ref(TjcSim *t, SimSrc *src, SimRef *r)
{
    const uint8_t *part[3];
    int len[3], np = 0;

    while (np < 3) {
        part[np] = src->p;
        while (src->p < src->end && (sim_is_name_char(*src->p) || *src->p == '[' || *src->p == ']')) {
            src->p++;
        }
        len[np] = src->p - part[np];
        if (!len[np]) {
            return 0x1a;
        }
        np++;
        if (src->p < src->end && *src->p == '.') {
            src->p++;
            continue;
        }
        break;
    }
    if (len[np - 1] >= 49) {
        return 0x23;
    }
    if (np == 1) {
        int sv = sim_sysvar_named(part[0], len[0]);
        uint32_t h;

        if (sv >= 0) {
            r->kind = REF_SYS;
            r->sys = sv;
            return SIM_OK;
        }
        h = sim_name_hash(part[0], len[0], false);
        for (unsigned i = 0; i < t->ngvars; i++) {
            if (sp32(t, t->gvars_at + 12 * i) == h) {
                r->kind = REF_GVAR;
                r->ram = sp32(t, t->gvars_at + 12 * i + 4);
                return SIM_OK;
            }
        }
        return 0x1a;
    }
    int pg = t->page, id;
    const uint8_t *on = part[np - 2];
    int ol = len[np - 2];
    if (np == 3) {
        if (len[0] > 3 && part[0][0] == 'p' && part[0][1] == '[') {
            pg = atoi((const char *)part[0] + 2);
        } else {
            pg = sim_page_named(t, part[0], len[0]);
        }
        if (pg < 0 || pg >= (int)t->npages) {
            return 0x1a;
        }
    }
    if (pg == t->page) {
        if (ol > 3 && on[0] == 'b' && on[1] == '[') {
            id = atoi((const char *)on + 2);
            if (id >= (int)t->nobj) {
                return 0x1a;
            }
        } else {
            id = sim_obj_named(t, on, ol);
        }
    } else {
        uint32_t names, nn, img, il;

        sim_page_area(t, pg, &names, &nn, &img, &il);
        id = sim_table_find(t, names, nn, sim_name_hash(on, ol, true));
        if (id >= 0 && sp8(t, t->objs_at + 206 * (sp16(t, t->pages_at + 16 * pg) + id) + 2) != 1) {
            return 0x1a;                         /* a local component of another page */
        }
    }
    if (id < 0) {
        return 0x1a;
    }
    return sim_att_ref(t, pg, id, part[np - 1], len[np - 1], r);
}

static inline uint32_t sim_desc_flags(TjcSim *t, SimRef *r)
{
    return sp32(t, r->desc + 20);
}

static int sim_read_sys(TjcSim *t, int sv, int32_t *v)
{
    switch (sv) {
    case SV_DP: *v = t->page; break;
    case SV_DIM: *v = t->dim; break;
    case SV_DIMS: *v = t->dims; break;
    case SV_BAUD: *v = t->baud; break;
    case SV_BAUDS: *v = sim_saved_baud(t); break;
    case SV_BKCMD: *v = t->bkcmd; break;
    case SV_SENDXY: *v = t->sendxy; break;
    case SV_RECMOD: *v = t->recmod; break;
    case SV_SPAX: *v = t->spax; break;
    case SV_SPAY: *v = t->spay; break;
    case SV_RAND: *v = g_random_int_range(0, G_MAXINT32); break;
    case SV_RED: *v = 0xf800; break;
    case SV_BLUE: *v = 0x001f; break;
    case SV_GRAY: *v = 0x8430; break;
    case SV_WHITE: *v = 0xffff; break;
    case SV_BLACK: *v = 0; break;
    case SV_GREEN: *v = 0x07e0; break;
    case SV_BROWN: *v = 0xbc40; break;
    case SV_YELLOW: *v = 0xffe0; break;
    case SV_WUP: *v = t->wup; break;
    case SV_THSP: *v = t->thsp; break;
    case SV_USSP: *v = t->ussp; break;
    case SV_THUP: *v = t->thup; break;
    case SV_USUP: *v = t->usup; break;
    case SV_SLEEP: *v = t->asleep; break;
    case SV_ADDR: *v = t->addr; break;
    default: *v = 0; break;
    }
    return SIM_OK;
}

static int sim_read(TjcSim *t, SimRef *r, SimVal *v)
{
    v->str = false;
    v->len = 0;
    switch (r->kind) {
    case REF_SYS:
        return sim_read_sys(t, r->sys, &v->n);
    case REF_GVAR:
        v->n = sr32(t, r->ram);
        return SIM_OK;
    }
    uint32_t fl = sim_desc_flags(t, r), a = sp32(t, r->desc + 4);
    int ty_ = fl & 15;

    if (!(fl & 0x20)) {
        v->n = a;                                /* a constant */
        return SIM_OK;
    }
    switch (ty_) {
    case 1: v->n = sr8(t, a); break;
    case 2: v->n = sr16(t, a); break;
    case 3: case 9: v->n = sr32(t, a); break;
    case 15: {
        const uint8_t *s = sr_str(t, a);
        int room = MIN(fl >> 8, SIM_STRMAX);

        v->str = true;
        v->len = s ? strnlen((const char *)s, MIN(room, (int)(t->ram_size - a))) : 0;
        memcpy(v->s, s, v->len);
        v->s[v->len] = 0;
        break;
    }
    default: v->n = (int16_t)sr16(t, a); break;
    }
    return SIM_OK;
}

/* the component on the page shown that owns an attribute, or -1 */
static int sim_owner(TjcSim *t, SimRef *r)
{
    uint32_t owner = sp32(t, r->desc), pg = sp8(t, r->desc + 16), id = sp8(t, r->desc + 17);

    if (t->page < 0) {
        return -1;
    }
    if (pg != 0xff) {
        return (int)pg == t->page && id < t->nobj && t->mem[id] == owner ? (int)id : -1;
    }
    if (owner >= t->page_base) {
        return -1;
    }
    for (unsigned i = 0; i < t->nobj; i++) {
        if (t->mem[i] == owner) {
            return i;
        }
    }
    return -1;
}

static void sim_timer_set(TjcSim *t, int id);
static void sim_anim_start(TjcSim *t, int id);
static void sim_call(TjcSim *t, int64_t at);
static void sim_anim_write(TjcSim *t, int id, int chg);
static bool sim_anim_valid(TjcSim *t, int vid);

/* whether an assignment would store what the attribute already holds (and be accepted) */
static bool sim_same_value(TjcSim *t, SimRef *r, SimVal *v)
{
    uint32_t fl = sim_desc_flags(t, r), a = sp32(t, r->desc + 4), size = fl >> 8;
    SimVal *cur;
    bool same;

    if (!(fl & 0x10) || !(fl & 0x20) || ((fl & 15) == 15) != v->str) {
        return false;
    }
    if (!v->str) {
        int ty_ = fl & 15;
        uint32_t old = ty_ == 1 ? sr8(t, a) : ty_ == 3 || ty_ == 9 ? sr32(t, a) : sr16(t, a);
        uint32_t mask = ty_ == 1 ? 0xff : ty_ == 3 || ty_ == 9 ? 0xffffffff : 0xffff;

        return v->n <= (int32_t)sp32(t, r->desc + 8) && v->n >= (int32_t)sp32(t, r->desc + 12) &&
               ((uint32_t)v->n & mask) == old && ty_ != 11 && ty_ != 12;
    }
    if (!size) {
        return false;
    }
    cur = g_new(SimVal, 1);
    same = sim_read(t, r, cur) == SIM_OK && cur->len == MIN(v->len, (int)size - 1) && !memcmp(cur->s, v->s, cur->len);
    g_free(cur);
    return same;
}

static int sim_write_sys(TjcSim *t, int sv, SimVal *v);
static int64_t sim_now_ms(TjcSim *t);
static int sim_goto_page(TjcSim *t, int n);

/* going to sleep: timers and redraws stop until the panel wakes */
static void sim_sleep(TjcSim *t)
{
    if (!t->asleep) {
        t->asleep = true;
        t->slept_at = sim_now_ms(t);
    }
}

/* waking up: to the page `wup` names (255: the same page); a touch that wakes the panel says so with 87 */
static void sim_wake(TjcSim *t, bool by_touch)
{
    if (!t->asleep) {
        return;
    }
    t->asleep = false;
    t->last_touch_ms = t->last_line_ms = sim_now_ms(t);
    /* timers were held, not moved on: one that fell due while the panel slept runs now */
    if (by_touch) {
        uint8_t b[4] = { 0x87, 0xff, 0xff, 0xff };

        sim_out(t, b, 4);
    }
    if (t->wup != 255 && t->wup < (int)t->npages) {
        sim_goto_page(t, t->wup);
    }
}

/* an assignment: the component (if shown) is erased and marked for redraw first, whether the value changes or not */
static int sim_write(TjcSim *t, SimRef *r, SimVal *v)
{
    if (r->kind == REF_SYS) {
        return v->str ? 0x1c : sim_write_sys(t, r->sys, v);
    }
    if (r->kind == REF_GVAR) {
        if (v->str) {
            return 0x1c;
        }
        sw32(t, r->ram, v->n);
        return SIM_OK;
    }
    uint32_t fl = sim_desc_flags(t, r), a = sp32(t, r->desc + 4), size = fl >> 8;
    int ty_ = fl & 15, owner = sim_owner(t, r), chg = sp8(t, r->desc + 19);

    if (owner >= 0 && sim_type(t, owner) == TY_GMOV && chg == 1 && (v->str || !sim_anim_valid(t, v->n))) {
        return SIM_SILENT;                       /* not an animation resource: nothing stored, no reply (SPEC 7.7) */
    }
    if (owner >= 0 && !(sim_same_value(t, r, v) && sim_redraw_same(t, owner))) {
        sim_invalidate(t, owner);
    }
    if (owner < 0 && sp8(t, r->desc + 16) != 0xff && sp32(t, r->desc) >= t->page_base) {
        t->screen_unsure = true;                 /* a local component of another page: its memory is this page's */
    }
    if (!(fl & 0x10) || !(fl & 0x20)) {
        return 0x1c;
    }
    if (ty_ == 15) {
        if (!v->str) {
            return 0x1c;
        }
        if (size) {
            int n = MIN(v->len, (int)size - 1);

            if (a + n < t->ram_size && t->ram + a != v->s) {
                memmove(t->ram + a, v->s, n);
                t->ram[a + n] = 0;
            }
        }
    } else {
        if (v->str) {
            return 0x1c;
        }
        if (v->n > (int32_t)sp32(t, r->desc + 8) || v->n < (int32_t)sp32(t, r->desc + 12)) {
            return 0x1c;
        }
        switch (ty_) {
        case 1: sw8(t, a, v->n); break;
        case 3: case 9: sw32(t, a, v->n); break;
        default: sw16(t, a, v->n); break;
        }
        if ((ty_ == 11 || ty_ == 12) && owner >= 0) {        /* x or y: the end moves with it */
            uint32_t b = t->mem[owner];

            sw16(t, b + 48, (int16_t)sr16(t, b + 40) + (int16_t)sr16(t, b + 44) - 1);
            sw16(t, b + 50, (int16_t)sr16(t, b + 42) + (int16_t)sr16(t, b + 46) - 1);
            sim_invalidate(t, owner);
        }
    }
    if (owner >= 0 && chg && chg < 128) {
        int oty = sim_type(t, owner);

        if (oty == TY_TIMER) {
            sim_timer_set(t, owner);
        } else if (oty == TY_GMOV) {
            sim_anim_write(t, owner, chg);
        }
    }
    return SIM_OK;
}

static int sim_write_sys(TjcSim *t, int sv, SimVal *v)
{
    int32_t n = v->n;

    switch (sv) {
    case SV_DP:
        if (n < 0 || n >= (int)t->npages) {
            return SIM_SILENT;
        }
        sim_goto_page(t, n);
        return SIM_OK;
    case SV_DIM:
    case SV_DIMS:
        n &= 0xff;
        t->dim = MIN(n, 100);
        if (sv == SV_DIMS) {
            t->dims = t->dim;
        }
        return SIM_OK;
    case SV_BKCMD:
        if (n < 0 || n > 3) {
            return SIM_SILENT;                   /* refused without a word, as the panel does */
        }
        t->bkcmd = n;
        return SIM_OK;
    case SV_BAUD:
    case SV_BAUDS:
        if (!sim_baud_valid(n)) {
            return SIM_SILENT;                   /* a rate the panel lacks: no reply, the line stays */
        }
        {
            if (sv == SV_BAUDS) {
                if ((uint32_t)n == sim_saved_baud(t)) {
                    return SIM_OK;
                }
                sim_save_baud(t, n);
            }
            t->baud = n;
        }
        return SIM_OK;
    case SV_RECMOD: t->recmod = n; return SIM_OK;
    case SV_SENDXY: t->sendxy = n; return SIM_OK;
    case SV_SPAX: t->spax = n; return SIM_OK;
    case SV_SPAY: t->spay = n; return SIM_OK;
    case SV_ADDR:
        if (n && (n < 256 || n > 2815)) {
            return 0x1c;
        }
        t->addr = n;
        return SIM_OK;
    case SV_WUP:
        if ((n < 0 || n >= (int)t->npages) && n != 255) {
            return 0x03;
        }
        t->wup = n;
        return SIM_OK;
    case SV_THSP:
    case SV_USSP:
        n = n > 0 && n < 3 ? 3 : MAX(n, 0);
        if (sv == SV_THSP) {
            t->thsp = n;
            t->last_touch_ms = sim_now_ms(t);
        } else {
            t->ussp = n;
            t->last_line_ms = sim_now_ms(t);
        }
        return SIM_OK;
    case SV_THUP: t->thup = !!n; return SIM_OK;
    case SV_USUP: t->usup = !!n; return SIM_OK;
    case SV_SLEEP:
        if (n == 1) {
            if (t->bkcmd == 1 || t->bkcmd == 3) {
                sim_reply(t, 0x01);              /* the panel answers before it sleeps, then as usual */
            }
            sim_sleep(t);
            return SIM_OK;
        }
        if (n == 0) {
            sim_wake(t, false);
            return SIM_OK;
        }
        return SIM_SILENT;
    case SV_DELAY:
        if (t->run >= 0) {
            t->delay_after = MAX(n, 0);          /* code: the wait comes at the end of its block */
        } else if (n > 0) {
            t->delay_until = sim_now_ms(t) + n;
        }
        return SIM_OK;
    case SV_RAND: case SV_RED: case SV_BLUE: case SV_GRAY: case SV_WHITE: case SV_BLACK: case SV_GREEN:
    case SV_BROWN: case SV_YELLOW:
        return 0x1c;
    }
    return SIM_OK;
}

/* one operand: a reference (*isref) or a value */
static int sim_operand(TjcSim *t, SimSrc *src, SimRef *r, SimVal *v, bool *isref)
{
    const uint8_t *p = src->p;

    *isref = false;
    v->str = false;
    v->len = 0;
    if (p >= src->end) {
        return 0x1a;
    }
    if (*p < 9) {
        if (!src->code || p + 5 > src->end) {
            return 0x1a;
        }
        uint32_t w = ldl_le_p(p + 1);
        src->p += 5;
        switch (*p) {
        case 1:
            r->kind = REF_ATT;
            r->desc = t->desc_at + 24 * w;
            *isref = true;
            return SIM_OK;
        case 3:
            v->n = w;
            return SIM_OK;
        case 4:
            r->kind = REF_SYS;
            r->sys = sim_sysvar_token(p[1], p[2]);
            *isref = true;
            return r->sys < 0 ? 0x1a : SIM_OK;
        case 5:
            r->kind = REF_GVAR;
            r->ram = w;
            *isref = true;
            return SIM_OK;
        }
        return 0x1a;
    }
    if (*p == '"') {
        p++;
        while (p < src->end && *p != '"') {
            if (*p == '\\') {
                if (p + 1 >= src->end) {
                    return 0x1a;
                }
                p++;
                if (*p == 'r') {
                    if (v->len + 2 <= SIM_STRMAX) {
                        v->s[v->len++] = '\r';
                        v->s[v->len++] = '\n';
                    }
                    p++;
                    continue;
                }
                if (*p != '\\' && *p != '"') {
                    return 0x20;
                }
            }
            if (v->len < SIM_STRMAX) {
                v->s[v->len++] = *p;
            }
            p++;
        }
        if (p >= src->end) {
            return 0x1a;
        }
        v->str = true;
        v->s[v->len] = 0;
        src->p = p + 1;
        return SIM_OK;
    }
    if (g_ascii_isdigit(*p) || (*p == '-' && p + 1 < src->end && g_ascii_isdigit(p[1]))) {
        bool neg = *p == '-';
        uint32_t n = 0;

        if (neg) {
            p++;
        }
        if (p + 1 < src->end && p[0] == '0' && p[1] == 'x') {
            int digits = 0;

            p += 2;
            while (p < src->end && g_ascii_isxdigit(*p)) {
                n = n << 4 | g_ascii_xdigit_value(*p++);
                digits++;
            }
            if (!digits || digits % 2 || digits > 8) {
                return 0x1a;
            }
        } else {
            while (p < src->end && g_ascii_isdigit(*p)) {
                n = n * 10 + (*p++ - '0');
            }
        }
        if (p < src->end && sim_is_name_char(*p)) {
            return 0x1a;
        }
        v->n = neg ? -n : n;
        src->p = p;
        return SIM_OK;
    }
    if (sim_is_name_char(*p)) {
        *isref = true;
        return sim_name_ref(t, src, r);
    }
    return 0x1a;
}

static int sim_value(TjcSim *t, SimSrc *src, SimVal *v)
{
    SimRef r;
    bool isref;
    int err = sim_operand(t, src, &r, v, &isref);

    if (err == SIM_OK && isref) {
        err = sim_read(t, &r, v);
    }
    return err;
}

static void sim_append(SimVal *a, const uint8_t *s, int n)
{
    n = MIN(n, SIM_STRMAX - a->len);
    memcpy(a->s + a->len, s, n);
    a->len += n;
    a->s[a->len] = 0;
}

/* a numeric expression, left to right with no precedence, or strings joined with + */
static int sim_expr(TjcSim *t, SimSrc *src, SimVal *v)
{
    int err = sim_value(t, src, v);
    SimVal *b;

    if (err != SIM_OK) {
        return err;
    }
    b = g_new(SimVal, 1);
    while (src->p < src->end) {
        uint8_t op = *src->p, op2 = src->p + 1 < src->end ? src->p[1] : 0;

        if (op == '<' && op2 == '<') {
            src->p += 2;
            op = 'L';
        } else if (op == '>' && op2 == '>') {
            src->p += 2;
            op = 'R';
        } else if (strchr("+-*/%|&^", op) && op) {
            src->p++;
        } else {
            break;
        }
        err = sim_value(t, src, b);
        if (err != SIM_OK) {
            break;
        }
        if (v->str || b->str) {
            if (op != '+' || !v->str || !b->str) {
                err = 0x1b;
                break;
            }
            sim_append(v, b->s, b->len);
            continue;
        }
        uint32_t x = v->n, y = b->n;
        switch (op) {
        case '+': x += y; break;
        case '-': x -= y; break;
        case '*': x *= y; break;
        case '/': x = y ? (uint32_t)((int64_t)(int32_t)x / (int32_t)y) : 0; break;
        case '%': x = y ? (uint32_t)((int64_t)(int32_t)x % (int32_t)y) : 0; break;
        case '|': x |= y; break;
        case '&': x &= y; break;
        case '^': x ^= y; break;
        case 'L': x = y < 32 ? x << y : 0; break;
        case 'R': x = y < 32 ? (uint32_t)((int32_t)x >> y) : 0; break;
        }
        v->n = x;
    }
    g_free(b);
    return err;
}

/* a whole argument as a numeric expression */
static int sim_number(TjcSim *t, SimSrc *a, int32_t *n)
{
    SimVal *v = g_new(SimVal, 1);
    int err = sim_expr(t, a, v);

    if (err == SIM_OK && a->p != a->end) {
        err = 0x1a;
    }
    if (err == SIM_OK && v->str) {
        err = 0x1b;
    }
    *n = v->n;
    g_free(v);
    return err;
}

/* split arguments at commas outside quotes and parentheses (tokens skipped whole); returns the count */
static int sim_split(SimSrc *s, SimSrc *args, int most)
{
    const uint8_t *p = s->p, *start = p;
    int n = 0, depth = 0;
    bool q = false;

    if (p >= s->end) {
        return 0;
    }
    while (p < s->end) {
        if (!q && *p < 9 && s->code) {
            p += 5;
            continue;
        }
        if (q) {
            if (*p == '\\' && p + 1 < s->end) {
                p += 2;
                continue;
            }
            if (*p == '"') {
                q = false;
            }
        } else if (*p == '"') {
            q = true;
        } else if (*p == '(') {
            depth++;
        } else if (*p == ')') {
            depth--;
        } else if (*p == ',' && !depth) {
            if (n < most) {
                args[n] = (SimSrc){ start, p, s->code };
            }
            n++;
            start = p + 1;
        }
        p++;
    }
    if (n < most) {
        args[n] = (SimSrc){ start, MIN(p, s->end), s->code };
    }
    return n + 1;
}

/* a component argument: a number, or a name on the page shown */
static int sim_arg_obj(TjcSim *t, SimSrc *a, int *id)
{
    int32_t n;

    if (a->p < a->end && (g_ascii_isdigit(*a->p) || *a->p < 9)) {
        int err = sim_number(t, a, &n);

        if (err != SIM_OK) {
            return 0x02;
        }
        *id = n;
        return SIM_OK;
    }
    *id = sim_obj_named(t, a->p, a->end - a->p);
    if (*id < 0) {
        SimSrc c = *a;

        if (sim_number(t, &c, &n) == SIM_OK) {
            *id = n;
            return SIM_OK;
        }
        return 0x02;
    }
    return SIM_OK;
}

/* ---- the page shown: timers, animations, page changes, clicks */

static int64_t sim_now_ms(TjcSim *t)
{
    int64_t ms = (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - t->boot_ns) / SCALE_MS;

    return ms - ms % SIM_TICK_MS;
}

static void sim_timer_set(TjcSim *t, int id)
{
    uint32_t b = t->mem[id];
    int i;

    for (i = 0; i < t->ntimers && (t->timers[i].id != id || t->timers[i].inertia); i++) {
    }
    if (!sr8(t, b + 30) || sim_event(t, id, EV_TIMER) < 0) {
        if (i < t->ntimers) {
            t->timers[i] = t->timers[--t->ntimers];
        }
        return;
    }
    if (i == t->ntimers) {
        if (t->ntimers == SIM_NTIMERS) {
            return;
        }
        t->ntimers++;
    }
    t->timers[i] = (SimTimer){ id, sim_now_ms(t) + sr16(t, b + 28), sr16(t, b + 28), false, 0 };
}

/* ---- animations (SPEC 7.7): the position is computed from a start time on the panel's clock; drawing one while it
 * plays stores the position in `tim`, picks the frame, and sets when it is due again */

static bool sim_anim_valid(TjcSim *t, int vid)
{
    uint32_t base;
    int n = 0;

    return sim_anim_frame(t, vid, 0, &base, &n) && n > 0;
}

static int sim_anim_dis(TjcSim *t, int id)
{
    return MAX(sr16(t, t->mem[id] + 62), 1);
}

/* (re)started at position `pos` */
static void sim_anim_restart(TjcSim *t, SimAnim *a, int32_t pos)
{
    int64_t now = sim_now_ms(t);
    int dis = sim_anim_dis(t, a->id);

    a->start = now - (int64_t)pos * 100 / dis;
    sw32(t, t->mem[a->id] + 64, (int32_t)((now - a->start) * dis / 100));
    a->due = now;
}

/* the frame for position p: the one whose [start, start + delay) holds it; the frame count past the last */
static int sim_anim_frame_at(TjcSim *t, int id, int64_t p, int64_t *ends)
{
    uint32_t base;
    int n = 0;

    *ends = 0;
    if (!sim_anim_frame(t, sr16(t, t->mem[id] + 56), 0, &base, &n) || n <= 0) {
        return 0;
    }
    for (int i = 0; i < n; i++) {
        int64_t fs = (int32_t)sp32(t, base + 40 * i + 28), fd = sp16(t, base + 40 * i + 24);

        if (p >= fs && p < fs + fd) {
            *ends = fs + fd;
            return i;
        }
    }
    return p < 0 ? 0 : n;
}

/* its resource's frame count and length into `qty` and `stim` (and with `size`, the animation's size into w and h) */
static void sim_anim_load(TjcSim *t, int id, bool size)
{
    uint32_t b = t->mem[id], h = t->anims_at + 76 * sr16(t, b + 56), base;
    int n = 0;

    if (!sim_anim_frame(t, sr16(t, b + 56), 0, &base, &n) || n <= 0) {
        return;
    }
    sw32(t, b + 76, n);
    sw32(t, b + 68, (int32_t)sp32(t, base + 40 * (n - 1) + 28) + sp16(t, base + 40 * (n - 1) + 24));
    if (size) {
        sw16(t, b + 44, sp16(t, h + 16));
        sw16(t, b + 46, sp16(t, h + 18));
        sw16(t, b + 48, (int16_t)sr16(t, b + 40) + (int16_t)sr16(t, b + 44) - 1);
        sw16(t, b + 50, (int16_t)sr16(t, b + 42) + (int16_t)sr16(t, b + 46) - 1);
    }
}

static void sim_anim_start(TjcSim *t, int id)
{
    SimAnim *a = sim_anim_of(t, id);

    if (!a) {
        if (t->nanim == ARRAY_SIZE(t->anims)) {
            return;                              /* past 32 a page: never started or advanced */
        }
        a = &t->anims[t->nanim++];
    }
    *a = (SimAnim){ id, 0, 0, -1, sr8(t, t->mem[id] + 58) };
    sim_anim_load(t, id, false);
    sim_anim_restart(t, a, (int32_t)sr32(t, t->mem[id] + 64));
    if (a->en != 1) {
        a->due = -1;
    }
}

/* drawing it (sim_redraw, shown or not): while it plays, its position into `tim`, the frame, the next due time; at the
 * end it loops or stops, and its play-finished code is scheduled */
static void sim_anim_drawn(TjcSim *t, int id)
{
    SimAnim *a = sim_anim_of(t, id);
    uint32_t b = t->mem[id];
    int64_t now = sim_now_ms(t), p, ends;
    int dis = sim_anim_dis(t, id);

    if (!a || sr8(t, b + 58) != 1) {
        return;
    }
    p = (now - a->start) * dis / 100;
    sw32(t, b + 64, (int32_t)p);
    a->frame = sim_anim_frame_at(t, id, p, &ends);
    if (ends) {
        a->due = now + MAX(MAX(ends - p, 100) * 100 / dis, 10);
        return;
    }
    if (sr8(t, b + 59)) {                        /* loop: back to the start (the lateness is dropped) */
        sw32(t, b + 64, 0);
        a->frame = 0;
        a->start = now;
        sim_anim_frame_at(t, id, 0, &ends);
        a->due = now + MAX(MAX(ends, 100) * 100 / dis, 10);
        sim_call(t, sim_event(t, id, EV_PLAYED));
        return;
    }
    sim_call(t, sim_event(t, id, EV_PLAYED));    /* it sees en 0 and tim = stim already */
    sw8(t, b + 58, 0);
    sw32(t, b + 64, (int32_t)sr32(t, b + 68));
    a->en = 0;
    a->due = -1;
}

/* whether drawing it now would show another frame than the one on the screen (while it plays): only then can a redraw
 * of what overlaps it change a pixel there (it would also store a fresher `tim`, which nothing then reads) */
static bool sim_anim_moved(TjcSim *t, int id)
{
    SimAnim *a = sim_anim_of(t, id);
    int64_t ends;

    if (!a || sr8(t, t->mem[id] + 58) != 1) {
        return false;
    }
    int fr = sim_anim_frame_at(t, id, (sim_now_ms(t) - a->start) * sim_anim_dis(t, id) / 100, &ends);

    return fr != a->frame || !ends;
}

/* a write to one of its attributes (by its handler: 1 vid, 2 en, 4 tim, 5 dis); it is redrawn after it */
static void sim_anim_write(TjcSim *t, int id, int chg)
{
    SimAnim *a = sim_anim_of(t, id);
    uint32_t b = t->mem[id];
    int en = sr8(t, b + 58);
    int64_t ends;

    if (!a) {
        return;
    }
    switch (chg) {
    case 1:                                      /* another resource: its frames, length and size, from the start */
        sw32(t, b + 64, 0);
        sim_anim_load(t, id, true);
        a->frame = 0;
        sim_anim_restart(t, a, 0);
        break;
    case 2:
        if (en == a->en) {
            return;
        }
        a->en = en;
        if (en == 0) {
            sw32(t, b + 64, 0);
            a->frame = 0;
            a->due = -1;
        } else if (en == 1) {
            int32_t tim = (int32_t)sr32(t, b + 64);

            sim_anim_restart(t, a, tim < (int32_t)sr32(t, b + 68) ? tim : 0);
        } else {
            a->due = -1;                         /* paused: tim and the frame stay as at the last draw */
        }
        return;
    case 4:                                      /* seek: the frame for it is drawn even when paused or stopped */
        sim_anim_restart(t, a, (int32_t)sr32(t, b + 64));
        a->frame = sim_anim_frame_at(t, id, (int32_t)sr32(t, b + 64), &ends);
        break;
    case 5:
        sim_anim_restart(t, a, (int32_t)sr32(t, b + 64));
        break;
    default:
        return;
    }
    if (en != 1) {
        a->due = -1;
    }
}

/* `init N`: a component's start on the page */
static int sim_init_obj(TjcSim *t, int id)
{
    if (id < 0 || id >= (int)t->nobj) {
        return 0x02;
    }
    switch (sim_type(t, id)) {
    case TY_TIMER:
        sim_timer_set(t, id);
        break;
    case TY_TOUCHCAP:
        if (sim_event(t, id, EV_PRESS) >= 0 || sim_event(t, id, EV_RELEASE) >= 0) {
            t->touch_cap = id;
        }
        break;
    case TY_GMOV:
        sim_anim_start(t, id);
        break;
    }
    return SIM_OK;
}

static void sim_enter_page(TjcSim *t, int n)
{
    uint32_t pr = t->pages_at + 16 * n, img, ilen;

    sim_flush_eeprom(t);
    t->ntimers = 0;
    t->nanim = 0;
    t->nstack = 0;
    t->next_page = -1;
    t->page = n;
    t->first = sp16(t, pr);
    t->nobj = MIN(sp8(t, pr + 2), SIM_MAXOBJ);
    t->page_desc = t->cb + sp32(t, pr + 8);
    t->start_code = sim_page_area(t, n, &t->names_at, &t->nnames, &img, &ilen);
    if (ilen >= 4 && t->page_base + ilen <= t->ram_size) {
        uint32_t extra = sp32(t, img + ilen - 4);

        memcpy(t->ram + t->page_base, t->prog + img, ilen);
        memset(t->ram + t->page_base + ilen, 0, MIN(extra, t->ram_size - t->page_base - ilen));
    }
    for (unsigned i = 0; i < t->nobj; i++) {
        t->mem[i] = sr32(t, t->page_base + 4 * i);
        t->layer[i] = i;
        sim_set_state(t, i, 0, ST_DRAWN | ST_PENDING);
    }
    sim_set_state(t, 0, ST_PENDING, 0);
    t->page_drawn = false;
    t->bg_snap = false;
    t->touch_cap = -1;
    t->pressed = -1;
    t->st_id = -1;
    t->run = t->start_code;
}

static int sim_goto_page(TjcSim *t, int n)
{
    if (n < 0 || n >= (int)t->npages) {
        return 0x03;
    }
    if (t->page >= 0 && t->next_page < 0) {
        int64_t ex = sim_event(t, 0, EV_EXIT);

        if (ex >= 0) {
            t->next_page = n;
            t->run = ex;
            return SIM_OK;
        }
    }
    sim_enter_page(t, n);
    return SIM_OK;
}

/* call a component's event code: the running code (if any) goes on after it */
static void sim_call(TjcSim *t, int64_t at)
{
    if (at < 0) {
        return;
    }
    if (t->run >= 0) {
        if (t->nstack == SIM_STACK) {
            warn_report("tjc-x2 (simulated): event code nested too deep");
            return;
        }
        t->stack[t->nstack++] = t->run;
    }
    t->run = at;
}

/* the press or release look of a component (`click`, a touch) */
static void sim_touch_look(TjcSim *t, int id, bool press)
{
    uint32_t b = t->mem[id];

    switch (sim_type(t, id)) {
    case TY_BUTTON: {
        int len = 0;

        sim_str_at(t, sr32(t, b + 76), &len);
        if (sr8(t, b + 56) == 3 && !len) {
            sw8(t, b + 72, press);
            return;
        }
        sim_invalidate(t, id);
        sw8(t, b + 72, press);
        break;
    }
    case TY_RADIO:
        if (press) {
            sim_invalidate(t, id);
            sw8(t, b + 60, !sr8(t, b + 60));
        }
        break;
    }
}

static int sim_click(TjcSim *t, int id, int press)
{
    if (id < 0 || id >= (int)t->nobj) {
        return 0x02;
    }
    if ((sim_state(t, id) & (ST_VISUAL | ST_EVENTS)) != (ST_VISUAL | ST_EVENTS) || (press != 0 && press != 1)) {
        return SIM_OK;
    }
    sim_touch_look(t, id, press);
    sim_call(t, sim_event(t, id, press ? EV_PRESS : EV_RELEASE));
    return SIM_OK;
}

/* a slider's value follows the finger (SPEC part 1, 5.6): the place along it from its start (the left, or the
 * bottom row of a vertical one) less half the thumb, within 0..length - thumb; whether the value changed */
static bool sim_slider_follow(TjcSim *t, int id, int x, int y, bool press)
{
    uint32_t b = t->mem[id];
    SimRect r = sim_rect(t, id);
    int mode = sr8(t, b + 56), maxv = sr16(t, b + 68), minv = sr16(t, b + 70), old = sr16(t, b + 66);
    int tw, th, len, tl, pos, val;
    int p0 = sim_slider_geom(t, id, r, old, &tw, &th, &len, &tl);

    pos = (mode ? r.y + r.h - 1 - y : x - r.x) - tl / 2;
    pos = MAX(0, MIN(pos, len - tl));
    val = len > tl ? pos * (maxv - minv + 1) / (len - tl) + minv : minv;
    val = MIN(val, maxv);
    if (press || sim_slider_geom(t, id, r, val, &tw, &th, &len, &tl) != p0) {
        sim_invalidate(t, id);
    }
    sw16(t, b + 66, val);
    return val != old;
}


/* the finger moved while down: the pressed slider follows it (its slide code runs when the value changes); a sliding
 * text follows at the touch controller's next poll (sim_stext_poll) */
static void sim_touch_move(TjcSim *t, int x, int y)
{
    int id = t->pressed;

    if (id < 0 || !(sim_state(t, id) & ST_VIS) || sim_type(t, id) != TY_SLIDER) {
        return;
    }
    if (sim_slider_follow(t, id, x, y, false)) {
        int64_t code = sim_event(t, id, EV_SLIDE);

        if (code >= 0) {
            sim_call(t, code);
        }
    }
}

/* ---- sliding text: drag and inertia (SPEC 7.6) */

/* x / 2^n rounded down, as an arithmetic shift does */
static int sim_asr(int x, int n)
{
    return x >= 0 ? x >> n : -((-x + (1 << n) - 1) >> n);
}

static int sim_inertia_of(TjcSim *t, int id)
{
    for (int i = 0; i < t->ntimers; i++) {
        if (t->timers[i].inertia && t->timers[i].id == id) {
            return i;
        }
    }
    return -1;
}

static void sim_stext_press(TjcSim *t, int id, int y)
{
    int k = sim_inertia_of(t, id);

    t->st_id = id;
    t->st_last = y;
    t->st_speed = 0;
    t->st_poll = sim_now_ms(t) / SIM_TOUCH_POLL_MS;
    sw8(t, t->mem[id] + 67, 1);                  /* the scroll bar shows */
    if (k >= 0) {
        memmove(&t->timers[k], &t->timers[k + 1], (t->ntimers - k - 1) * sizeof(SimTimer));
        t->ntimers--;
    }
}

/* the release: the inertia speed from where the text is and how fast the finger went, and an entry in the timer
 * table that moves it every 100 ms (none when the table is full: one place is the panel's own) */
static void sim_stext_release(TjcSim *t, int id)
{
    uint32_t b = t->mem[id];
    int32_t vy = (int32_t)sr32(t, b + 96), maxy = (int32_t)sr32(t, b + 92);
    int v = vy < 0 ? 16 : vy > maxy ? -16 : sim_asr(t->st_speed * sr8(t, b + 69), 3);

    t->st_id = -1;
    sim_invalidate(t, id);
    if (t->ntimers < SIM_NTIMERS - 1) {
        t->timers[t->ntimers++] = (SimTimer){ id, sim_now_ms(t) + 100, 100, true, v };
    }
}

/* the touch controller's poll (every 32 ms of the panel's clock) while a sliding text is held: it follows the finger
 * 1:1; the smoothed speed is updated on every poll, so holding still halves it */
static void sim_stext_poll(TjcSim *t, int64_t now)
{
    int id = t->st_id;
    int64_t poll = now / SIM_TOUCH_POLL_MS;

    if (id < 0 || !t->tdown || poll == t->st_poll || t->run >= 0 || !t->page_drawn) {
        return;
    }
    t->st_poll = poll;
    uint32_t b = t->mem[id];
    int dy = t->st_last - t->ty;

    t->st_speed = sim_asr(t->st_speed + dy, 1);
    if (dy) {
        int32_t maxy = (int32_t)sr32(t, b + 92);
        int32_t vy = (int32_t)sr32(t, b + 96) + dy;

        sw32(t, b + 96, MAX(-32, MIN(vy, maxy + 32)));   /* drawing would hold it there before the next poll */
        t->st_last = t->ty;
        sim_invalidate(t, id);
        if (!(poll & 1)) {
            sim_call(t, sim_event(t, id, EV_SLIDE));
        }
    }
}

static int sim_decay(int v)
{
    return v * 420 / 512;                        /* toward zero */
}

/* an inertia tick (the entry already re-armed): the text coasts, springs back from past an end, the scroll bar goes
 * a second after it stops; whether the entry stays */
static bool sim_inertia_tick(TjcSim *t, SimTimer *tm)
{
    uint32_t b = t->mem[tm->id];
    int32_t vy = (int32_t)sr32(t, b + 96), maxy = (int32_t)sr32(t, b + 92);
    int v = tm->v;

    if (v) {
        if (vy < 0) {
            vy += v;
            v = sim_decay(v);
            if (vy >= 0) {
                vy = 0;
                v = 0;
            } else if (vy <= -32) {
                v = 16;
            }
        } else if (vy > maxy) {
            vy += v;
            v = sim_decay(v);
            if (vy <= maxy) {
                vy = maxy;
                v = 0;
            } else if (vy >= maxy + 32) {
                v = -16;
            }
        } else {
            vy += v;
            v = sim_decay(v);
        }
        sw32(t, b + 96, vy);
        tm->v = v;
        sim_invalidate(t, tm->id);
        if (v) {
            return true;
        }
    }
    if (sr8(t, b + 67) == 1) {
        if (vy < 0) {
            tm->v = 16;
        } else if (vy > maxy) {
            tm->v = -16;
        } else {
            sw8(t, b + 67, 2);
            tm->period = 1000;
            tm->due += 900;
        }
        return true;
    }
    sw8(t, b + 67, 0);
    sim_invalidate(t, tm->id);
    return false;
}

/* a touch from the screen: hit-test from the top layer down, strictly inside a component's edges */
static void sim_touch_event(TjcSim *t, unsigned x, unsigned y, bool down)
{
    int id = -1;

    if (down == t->tdown) {
        if (down && ((int)x != t->tx || (int)y != t->ty)) {
            t->tx = x;
            t->ty = y;
            if (t->page >= 0 && !t->asleep) {
                sim_touch_move(t, x, y);
            }
        }
        return;
    }
    t->tdown = down;
    t->tx = x;
    t->ty = y;
    if (t->page < 0) {
        return;
    }
    t->last_touch_ms = sim_now_ms(t);
    if (t->sendxy || t->asleep) {
        uint8_t b[9] = { t->asleep ? 0x68 : 0x67, x >> 8, x, y >> 8, y, down, 0xff, 0xff, 0xff };

        sim_out(t, b, 9);
    }
    if (t->asleep) {
        if (!down && t->thup) {
            sim_wake(t, true);
        }
        return;
    }
    if (down) {
        for (int k = t->nobj - 1; k >= 0; k--) {
            int i = t->layer[k];
            uint32_t st = sim_state(t, i);
            uint32_t b = t->mem[i];

            if ((st & (ST_VIS | ST_VISUAL)) != (ST_VIS | ST_VISUAL)) {
                continue;
            }
            int x0 = (int16_t)sr16(t, b + 40), y0 = (int16_t)sr16(t, b + 42);
            int x1 = (int16_t)sr16(t, b + 48), y1 = (int16_t)sr16(t, b + 50);
            if (x0 < (int)x && (int)x < x1 && y0 < (int)y && (int)y < y1) {
                id = i;
                break;
            }
        }
        if (id < 0 || !(sim_state(t, id) & ST_TOUCH)) {
            return;
        }
        t->pressed = id;
    } else {
        id = t->pressed;
        t->pressed = -1;
        if (id < 0 || !(sim_state(t, id) & ST_VIS)) {
            t->st_id = -1;
            return;
        }
    }
    sim_touch_look(t, id, down);
    if (sim_type(t, id) == TY_SLIDER && down) {
        sim_slider_follow(t, id, x, y, true);
    } else if (sim_type(t, id) == TY_SLTEXT) {
        if (down) {
            sim_stext_press(t, id, y);
        } else if (t->st_id == id) {
            sim_stext_release(t, id);
        }
    }
    int64_t code = sim_event(t, id, down ? EV_PRESS : EV_RELEASE);
    if (code < 0) {
        sim_redraw(t);
    }
    /* the touch capture's code is scheduled after the component's and so runs first */
    if (t->touch_cap >= 0 && t->run < 0) {
        int64_t cc = sim_event(t, t->touch_cap, down ? EV_PRESS : EV_RELEASE);

        sw8(t, t->mem[t->touch_cap] + 28, id);
        if (cc >= 0) {
            if (code >= 0 && t->nstack < SIM_STACK) {
                t->stack[t->nstack++] = code;
            }
            t->run = cc;
            return;
        }
    }
    if (code >= 0) {
        sim_call(t, code);
    }
}

/* ---- instructions */

typedef struct SimCall {
    TjcSim *t;
    SimSrc *a;                          /* the arguments */
    int n;
    SimSrc raw;                         /* the text after the name */
    bool code;
} SimCall;

typedef int (*SimFn)(SimCall *c);

static int in_page(SimCall *c)
{
    TjcSim *t = c->t;
    int32_t n;
    SimSrc a = c->a[0];
    int err = sim_number(t, &a, &n);

    if (err != SIM_OK) {
        n = sim_page_named(t, c->a[0].p, c->a[0].end - c->a[0].p);
        if (n < 0) {
            return 0x03;
        }
    }
    return sim_goto_page(t, n);
}

static int in_vis(SimCall *c)
{
    TjcSim *t = c->t;
    int id, err = sim_arg_obj(t, &c->a[0], &id);
    int32_t on;

    if (err != SIM_OK) {
        return err;
    }
    err = sim_number(t, &c->a[1], &on);
    if (err != SIM_OK) {
        return err;
    }
    if (id == 255) {
        if (!on) {
            for (unsigned i = 1; i < t->nobj; i++) {
                sim_set_state(t, i, 0, ST_VIS | ST_DRAWN);
            }
            sim_set_state(t, 0, ST_PENDING, 0);
            return SIM_OK;
        }
        for (unsigned i = 1; i < t->nobj; i++) {
            if (!(sim_state(t, i) & ST_VIS)) {
                sim_set_state(t, i, ST_VIS | ST_PENDING, 0);
                if (sim_state(t, i) & ST_VISUAL) {
                    sim_cascade(t, sim_rect(t, i), i);
                }
            }
        }
        return SIM_OK;
    }
    if (id < 0 || id >= (int)t->nobj) {
        return 0x02;
    }
    if (!id) {
        return SIM_OK;
    }
    if (!on) {
        if (sim_state(t, id) & ST_DRAWN) {
            SimRect r = sim_rect(t, id);

            sim_erase_rect(t, r);
            sim_set_state(t, id, 0, ST_DRAWN);
            sim_cascade(t, r, id);
        }
        sim_set_state(t, id, 0, ST_VIS);
    } else if (!(sim_state(t, id) & ST_VIS)) {
        sim_set_state(t, id, ST_VIS | ST_PENDING, 0);
        if (sim_state(t, id) & ST_VISUAL) {
            sim_cascade(t, sim_rect(t, id), id);
        }
    }
    return SIM_OK;
}

static int in_tsw(SimCall *c)
{
    TjcSim *t = c->t;
    int id, err = sim_arg_obj(t, &c->a[0], &id);
    int32_t on;

    if (err != SIM_OK) {
        return err;
    }
    err = sim_number(t, &c->a[1], &on);
    if (err != SIM_OK) {
        return err;
    }
    if (id == 255) {
        for (unsigned i = 0; i < t->nobj; i++) {
            sim_set_state(t, i, on ? ST_TOUCH : 0, on ? 0 : ST_TOUCH);
        }
        return SIM_OK;
    }
    if (id < 0 || id >= (int)t->nobj) {
        return 0x02;
    }
    sim_set_state(t, id, on ? ST_TOUCH : 0, on ? 0 : ST_TOUCH);
    return SIM_OK;
}

static int in_ref(SimCall *c)
{
    TjcSim *t = c->t;
    int id, err = sim_arg_obj(t, &c->a[0], &id);

    if (err != SIM_OK) {
        return err;
    }
    if (id < 0 || id >= (int)t->nobj) {
        return 0x02;
    }
    if (!id) {
        sim_set_state(t, 0, ST_PENDING, 0);
    } else {
        sim_invalidate(t, id);
    }
    return SIM_OK;
}

static int in_click(SimCall *c)
{
    TjcSim *t = c->t;
    int id, err = sim_arg_obj(t, &c->a[0], &id);
    int32_t press;

    if (err != SIM_OK) {
        return err;
    }
    err = sim_number(t, &c->a[1], &press);
    if (err != SIM_OK) {
        return err;
    }
    return sim_click(t, id, press);
}

static int in_get(SimCall *c)
{
    SimVal *v = g_new(SimVal, 1);
    SimSrc a = c->a[0];
    int err = sim_value(c->t, &a, v);
    uint8_t ff[3] = { 0xff, 0xff, 0xff };

    if (err == SIM_OK && a.p != a.end) {
        err = 0x1a;
    }
    if (err == SIM_OK) {
        if (v->str) {
            uint8_t h = 0x70;

            sim_out(c->t, &h, 1);
            sim_out(c->t, v->s, v->len);
        } else {
            uint8_t b[5] = { 0x71 };

            stl_le_p(b + 1, v->n);
            sim_out(c->t, b, 5);
        }
        sim_out(c->t, ff, 3);
    }
    g_free(v);
    return err;
}

static int in_sendme(SimCall *c)
{
    uint8_t b[5] = { 0x66, c->t->page, 0xff, 0xff, 0xff };

    sim_out(c->t, b, 5);
    return SIM_OK;
}

static int sim_print(SimCall *c, int32_t n)
{
    SimVal *v = g_new(SimVal, 1);
    SimSrc a = c->a[0];
    int err = sim_expr(c->t, &a, v);

    if (err == SIM_OK && a.p != a.end) {
        err = 0x1a;
    }
    if (err == SIM_OK) {
        if (v->str) {
            sim_out(c->t, v->s, n <= 0 || n > v->len ? v->len : n);
        } else {
            uint8_t b[4];

            stl_le_p(b, v->n);
            sim_out(c->t, b, n <= 0 || n > 4 ? 4 : n);
        }
    }
    g_free(v);
    return err;
}

static int in_print(SimCall *c)
{
    return sim_print(c, 0);
}

static int in_prints(SimCall *c)
{
    int32_t n;
    int err = sim_number(c->t, &c->a[1], &n);

    return err != SIM_OK ? err : sim_print(c, n);
}

static int in_printh(SimCall *c)
{
    uint8_t out[SIM_LINEBUF];
    int n = 0;

    /* the text in steps of 3 characters: two hex digits and a separator */
    for (const uint8_t *p = c->raw.p; p + 2 <= c->raw.end && n < SIM_LINEBUF; p += 3) {
        if (!g_ascii_isxdigit(p[0]) || !g_ascii_isxdigit(p[1])) {
            return 0x1a;
        }
        out[n++] = g_ascii_xdigit_value(p[0]) << 4 | g_ascii_xdigit_value(p[1]);
    }
    sim_out(c->t, out, n);
    return SIM_OK;
}

/* the conditional jump `i A,B,cmp,distance` (if, while, for) */
static int in_if(SimCall *c)
{
    TjcSim *t = c->t;
    SimVal *a, *b;
    int32_t cmp, d;
    int err;
    bool res = false;

    if (!c->code) {
        return 0x00;
    }
    a = g_new(SimVal, 1);
    b = g_new(SimVal, 1);
    err = sim_expr(t, &c->a[0], a);
    if (err == SIM_OK) {
        err = sim_expr(t, &c->a[1], b);
    }
    if (err == SIM_OK) {
        err = sim_number(t, &c->a[2], &cmp);
    }
    if (err == SIM_OK) {
        err = sim_number(t, &c->a[3], &d);
    }
    if (err == SIM_OK) {
        if (a->str != b->str) {
            res = false;
        } else if (a->str) {
            bool eq = a->len == b->len && !memcmp(a->s, b->s, a->len);

            res = cmp == 1 ? eq : cmp == 6 ? !eq : false;
        } else {
            switch (cmp) {
            case 1: res = a->n == b->n; break;
            case 2: res = a->n < b->n; break;
            case 3: res = a->n > b->n; break;
            case 4: res = a->n <= b->n; break;
            case 5: res = a->n >= b->n; break;
            case 6: res = a->n != b->n; break;
            }
        }
        if (!res && t->run >= 0) {
            t->run += d;
        }
    }
    g_free(a);
    g_free(b);
    return err;
}

static int in_init(SimCall *c)
{
    int32_t id;
    int err = sim_number(c->t, &c->a[0], &id);

    return err != SIM_OK ? err : sim_init_obj(c->t, id);
}

static int in_doevents(SimCall *c)
{
    sim_redraw(c->t);
    return SIM_OK;
}

static int in_btlen(SimCall *c)
{
    TjcSim *t = c->t;
    SimVal *v = g_new(SimVal, 1);
    SimRef r;
    bool isref;
    int err = sim_expr(t, &c->a[0], v);

    if (err == SIM_OK && !v->str) {
        err = 0x1b;
    }
    if (err == SIM_OK) {
        SimSrc d = c->a[1];
        SimVal *dummy = g_new(SimVal, 1);

        err = sim_operand(t, &d, &r, dummy, &isref);
        g_free(dummy);
        if (err == SIM_OK && !isref) {
            err = 0x1b;
        }
        if (err == SIM_OK) {
            v->str = false;
            v->n = v->len;
            err = sim_write(t, &r, v);
        }
    }
    g_free(v);
    return err;
}

/* the second argument of wepo / repo: an EEPROM address */
static int in_wepo(SimCall *c)
{
    TjcSim *t = c->t;
    SimVal *v = g_new(SimVal, 1);
    int32_t addr;
    int err = sim_number(t, &c->a[1], &addr);

    if (err == SIM_OK) {
        SimSrc a = c->a[0];
        SimRef r;
        bool isref;

        err = sim_operand(t, &a, &r, v, &isref);
        if (err == SIM_OK && isref) {
            err = sim_read(t, &r, v);
        }
        if (err == SIM_OK) {
            int len = 4;
            uint8_t buf[SIM_STRMAX + 4];

            if (v->str) {
                len = isref && r.kind == REF_ATT ? (int)(sim_desc_flags(t, &r) >> 8) : v->len + 1;
                len = MIN(len, SIM_STRMAX);
                memset(buf, 0, len);
                if (isref && r.kind == REF_ATT) {
                    uint32_t at = sp32(t, r.desc + 4);

                    for (int i = 0; i < len; i++) {
                        buf[i] = sr8(t, at + i);
                    }
                } else {
                    memcpy(buf, v->s, MIN(v->len, len));
                }
            } else {
                stl_le_p(buf, v->n);
            }
            if (addr < 0 || addr + len > 1024) {
                err = 0x1d;
            } else {
                sim_eep_load(t);
                memcpy(t->eep + addr, buf, len);
                t->eep_dirty = true;
                if (!t->eep_flush_due) {
                    t->eep_flush_due = sim_now_ms(t) + SIM_EEP_FLUSH_MS;
                }
            }
        }
    }
    g_free(v);
    return err;
}

static int in_repo(SimCall *c)
{
    TjcSim *t = c->t;
    SimVal *v = g_new(SimVal, 1);
    int32_t addr;
    SimSrc a = c->a[0];
    SimRef r;
    bool isref;
    int err = sim_number(t, &c->a[1], &addr);

    if (err == SIM_OK) {
        err = sim_operand(t, &a, &r, v, &isref);
        if (err == SIM_OK && !isref) {
            err = 0x1a;
        }
    }
    if (err == SIM_OK) {
        bool str = r.kind == REF_ATT && (sim_desc_flags(t, &r) & 15) == 15;
        int len = str ? (int)(sim_desc_flags(t, &r) >> 8) - 1 : 4;

        if (addr < 0 || addr + MAX(len, 0) > 1024 || addr > 1023) {
            err = 0x1d;
        } else {
            sim_eep_load(t);
            if (str) {
                v->str = true;
                v->len = MIN(MAX(len, 0), SIM_STRMAX);
                memcpy(v->s, t->eep + addr, v->len);
                v->s[v->len] = 0;
                v->len = strnlen((const char *)v->s, v->len);
            } else {
                v->str = false;
                v->n = ldl_le_p(t->eep + addr);
            }
            err = sim_write(t, &r, v);
        }
    }
    g_free(v);
    return err;
}

static int in_covx(SimCall *c)
{
    TjcSim *t = c->t;
    SimVal *v = g_new(SimVal, 1), *dv = g_new(SimVal, 1);
    int32_t len, fmt;
    SimSrc d = c->a[1];
    SimRef r;
    bool isref;
    int err = sim_expr(t, &c->a[0], v);

    if (err == SIM_OK) {
        err = sim_number(t, &c->a[2], &len);
    }
    if (err == SIM_OK) {
        err = sim_number(t, &c->a[3], &fmt);
    }
    if (err == SIM_OK) {
        err = sim_operand(t, &d, &r, dv, &isref);
        if (err == SIM_OK && !isref) {
            err = 0x1b;
        }
    }
    if (err == SIM_OK) {
        err = sim_read(t, &r, dv);
    }
    if (err == SIM_OK) {
        if (v->str == dv->str) {
            err = 0x1b;
        } else if (v->str) {
            int i = 0, n = 0;
            bool neg = false;

            if (i < v->len && v->s[i] == '-') {
                neg = true;
                i++;
            }
            for (; i < v->len; i++) {
                if (fmt == 1 && v->s[i] == ',') {
                    continue;
                }
                if (!g_ascii_isdigit(v->s[i])) {
                    break;
                }
                n = n * 10 + (v->s[i] - '0');
            }
            dv->str = false;
            dv->n = neg ? -n : n;
            err = sim_write(t, &r, dv);
        } else {
            char out[64];

            if (fmt == 2) {
                int nd = len > 0 ? MIN(len, 8) : 0;
                char tmp[16];

                snprintf(tmp, sizeof(tmp), "%08X", (uint32_t)v->n);
                if (!nd) {
                    nd = 8;
                    while (nd > 2 && tmp[8 - nd] == '0' && tmp[9 - nd] == '0') {
                        nd -= 2;
                    }
                }
                snprintf(out, sizeof(out), "%s", tmp + 8 - nd);
            } else {
                sim_format_number(v->n, len, fmt, out);
            }
            dv->str = true;
            dv->len = strlen(out);
            memcpy(dv->s, out, dv->len + 1);
            err = sim_write(t, &r, dv);
        }
    }
    g_free(v);
    g_free(dv);
    return err;
}

static int in_cls(SimCall *c)
{
    c->t->screen_unsure = true;
    int32_t col;
    int err = sim_number(c->t, &c->a[0], &col);

    if (err == SIM_OK) {
        sim_fill(c->t, (SimRect){ 0, 0, SIM_W, SIM_H }, col);
    }
    return err;
}

static int in_fill(SimCall *c)
{
    c->t->screen_unsure = true;
    int32_t v[5];

    for (int i = 0; i < 5; i++) {
        int err = sim_number(c->t, &c->a[i], &v[i]);

        if (err != SIM_OK) {
            return err;
        }
    }
    sim_fill(c->t, (SimRect){ v[0], v[1], v[2], v[3] }, v[4]);
    return SIM_OK;
}

static int in_pic(SimCall *c)
{
    c->t->screen_unsure = true;
    int32_t v[3];

    for (int i = 0; i < 3; i++) {
        int err = sim_number(c->t, &c->a[i], &v[i]);

        if (err != SIM_OK) {
            return err;
        }
    }
    SimPic *p = sim_pic(c->t, v[2]);
    if (!p) {
        return 0x04;
    }
    sim_pic_draw(c->t, p, v[0], v[1], 0, 0, p->w, p->h, (SimRect){ 0, 0, SIM_W, SIM_H });
    return SIM_OK;
}

static int in_xstr(SimCall *c)
{
    c->t->screen_unsure = true;
    int32_t v[10];
    SimVal *s = g_new(SimVal, 1);
    SimText a;
    int err;

    for (int i = 0; i < 10; i++) {
        err = sim_number(c->t, &c->a[i], &v[i]);
        if (err != SIM_OK) {
            g_free(s);
            return err;
        }
    }
    err = sim_expr(c->t, &c->a[10], s);
    if (err == SIM_OK && !s->str) {
        err = 0x1b;
    }
    if (err == SIM_OK) {
        a = (SimText){ .box = { v[0], v[1], v[2], v[3] }, .font = v[4], .pco = v[5], .bco = v[6], .xcen = v[7],
                       .ycen = v[8], .sta = v[9], .isbr = true, .txt = s->s, .len = s->len };
        err = sim_text(c->t, &a);
    }
    g_free(s);
    return err;
}

/* a file name argument: a string value */
static int sim_arg_name(SimCall *c, SimSrc *a, char *out)
{
    SimVal *v = g_new(SimVal, 1);
    int err = sim_expr(c->t, a, v);

    if (err == SIM_OK && !v->str) {
        err = 0x1b;
    }
    if (err == SIM_OK) {
        snprintf(out, 256, "%.*s", v->len, v->s);
    }
    g_free(v);
    return err;
}

static int in_delfile(SimCall *c)
{
    char name[256];
    int err = sim_arg_name(c, &c->a[0], name);
    SimFile *f;

    if (err != SIM_OK) {
        return err;
    }
    /* deleting from the RAM file system always succeeds, and the page is redrawn */
    f = sim_file(c->t, name);
    if (f) {
        g_ptr_array_remove(c->t->files, f);
    }
    if (c->t->page >= 0) {
        sim_set_state(c->t, 0, ST_PENDING, 0);
    }
    return SIM_OK;
}

/* `twfile "ram/NAME",SIZE`: the file is made, FE FF FF FF said, and the line carries packets until it is whole */
static int in_twfile(SimCall *c)
{
    TjcSim *t = c->t;
    char name[256];
    int32_t size;
    uint32_t used = 0;
    int err = sim_arg_name(c, &c->a[0], name);
    uint8_t fe[4] = { 0xfe, 0xff, 0xff, 0xff };
    SimFile *f;

    if (err == SIM_OK) {
        err = sim_number(t, &c->a[1], &size);
    }
    if (err != SIM_OK) {
        return err;
    }
    f = sim_file(t, name);
    if (f) {
        g_ptr_array_remove(t->files, f);
    }
    for (unsigned i = 0; i < t->files->len; i++) {
        used += ((SimFile *)g_ptr_array_index(t->files, i))->data->len;
    }
    if (!name[0] || strlen(name) > 251 || strncmp(name, "ram/", 4) || size <= 0 || used + size > t->fs_size) {
        return 0x06;
    }
    f = g_new0(SimFile, 1);
    snprintf(f->name, sizeof(f->name), "%s", name);
    f->data = g_byte_array_sized_new(size);
    g_ptr_array_add(t->files, f);
    t->tw_file = f;
    t->tw_size = size;
    t->tw_got = t->tw_next = 0;
    t->tw_hlen = t->tw_dgot = 0;
    sim_out(t, fe, 4);
    return SIM_OK;
}

static uint32_t sim_frame_sum(const uint8_t *p, unsigned n, int type);

/* a byte of a twfile transfer: 12-byte packet headers (3A A1 BB 44 7F FF FE, check type, number, length), then the
 * data; 05 for each packet taken (a repeated one too), 04 for a bad one, FD FF FF FF when the file is whole */
static void sim_tw_byte(TjcSim *t, uint8_t c, int64_t at_ns)
{
    static const uint8_t magic[7] = { 0x3a, 0xa1, 0xbb, 0x44, 0x7f, 0xff, 0xfe };
    uint8_t b5 = 0x05, b4 = 0x04, fd[4] = { 0xfd, 0xff, 0xff, 0xff };

    if (at_ns - t->tw_last_ns > 16 * SCALE_MS) {
        t->tw_hlen = 0;                          /* a pause: whatever comes next starts a packet */
    }
    t->tw_last_ns = at_ns;
    if (t->tw_hlen < 12) {
        if (t->tw_hlen < 7 && c != magic[t->tw_hlen]) {
            t->tw_hlen = c == magic[0];
            t->tw_hdr[0] = c;
            return;
        }
        t->tw_hdr[t->tw_hlen++] = c;
        if (t->tw_hlen == 12) {
            unsigned num = lduw_le_p(t->tw_hdr + 8);

            t->tw_dlen = lduw_le_p(t->tw_hdr + 10);
            t->tw_dgot = 0;
            if (!t->tw_dlen && num == 0xffff) {  /* the sender gives up */
                t->tw_file = NULL;
                sim_out(t, fd, 4);
            } else if (t->tw_dlen > 4096 + 4) {
                t->tw_hlen = 0;
                sim_out(t, &b4, 1);
            }
        }
        return;
    }
    t->tw_buf[t->tw_dgot++] = c;
    if (t->tw_dgot < t->tw_dlen) {
        return;
    }
    unsigned num = lduw_le_p(t->tw_hdr + 8), type = t->tw_hdr[7], n = t->tw_dlen;
    bool ok = true;

    t->tw_hlen = 0;
    if (type == 1) {
        ok = n >= 2 && sim_frame_sum(t->tw_buf, n - 2, 1) == lduw_le_p(t->tw_buf + n - 2);
        n -= 2;
    } else if (type == 10) {
        ok = n >= 4 && sim_crc_bytes(0xffffffff, t->tw_buf, n - 4) == ldl_le_p(t->tw_buf + n - 4);
        n -= 4;
    }
    if (!ok || (num != t->tw_next && num + 1 != t->tw_next)) {
        sim_out(t, &b4, 1);
        return;
    }
    if (num + 1 == t->tw_next) {
        sim_out(t, &b5, 1);                      /* sent again: taken, not stored */
        return;
    }
    n = MIN(n, t->tw_size - t->tw_got);
    g_byte_array_append(t->tw_file->data, t->tw_buf, n);
    t->tw_got += n;
    t->tw_next++;
    if (t->tw_got >= t->tw_size) {
        t->tw_file = NULL;
        if (t->page >= 0) {
            sim_set_state(t, 0, ST_PENDING, 0);
        }
        sim_out(t, fd, 4);
    } else {
        sim_out(t, &b5, 1);
    }
}

/* ---- program download (`whmi-wri SIZE,BAUD,RES`, SPEC part 2, 8): the program goes into the flash where the
 * emulated panel keeps it (0x160000), 4096 bytes a block, each answered 05; then the panel starts again with it */

/* the program in flash read again (after a download, or one cut short): its tables, a panel memory of its size, no
 * picture of the old one kept */
static void sim_reload(TjcSim *t)
{
    for (int i = 0; i < SIM_PICCACHE; i++) {
        g_free(t->pics[i].px);
        g_free(t->pics[i].alpha);
        memset(&t->pics[i], 0, sizeof(t->pics[i]));
    }
    t->ok = sim_parse(t);
    g_free(t->ram);
    t->ram = t->ok ? g_malloc0(t->ram_size) : NULL;
}

static void sim_dl_end(TjcSim *t)
{
    timer_del(t->dl_timer);
    t->dl = DL_NONE;
    sim_reload(t);
}

/* the download screen: our own, a bar that fills as the blocks come (the panel shows text in its built-in font);
 * red where the download stopped */
static void sim_dl_screen(TjcSim *t, bool fresh)
{
    const int x0 = 200, y0 = 228, w = 400, h = 24;
    int fill = t->dl_size ? (int)((uint64_t)t->dl_got * (w - 4) / t->dl_size) : 0;
    uint16_t c = t->dl == DL_STOPPED ? 0xf800 : 0xffff;

    if (fresh) {
        for (int i = 0; i < SIM_W * SIM_H; i++) {
            t->fb[i] = 0;
        }
        for (int x = x0; x < x0 + w; x++) {
            t->fb[y0 * SIM_W + x] = t->fb[(y0 + h - 1) * SIM_W + x] = 0xffff;
        }
        for (int y = y0; y < y0 + h; y++) {
            t->fb[y * SIM_W + x0] = t->fb[y * SIM_W + x0 + w - 1] = 0xffff;
        }
        sim_dirty(t, 0, 0, SIM_W, SIM_H);
    }
    if (t->dl == DL_STOPPED) {
        fill = w - 4;
    }
    for (int y = y0 + 2; y < y0 + h - 2; y++) {
        for (int x = x0 + 2; x < x0 + 2 + fill; x++) {
            t->fb[y * SIM_W + x] = c;
        }
    }
    sim_dirty(t, x0, y0, w, h);
}

/* `whmi-wri` / `whmi-wris` on receipt: the line goes over to BAUD, the room is erased, and 05 comes about 250 ms later */
static void sim_dl_start(TjcSim *t, const uint8_t *p, unsigned n, bool resume)
{
    char a[64];
    unsigned long size, baud;
    char *e;
    uint32_t room = t->m->flash_size - TJC_FLASH_PROGRAM;

    n = MIN(n, sizeof(a) - 1);
    memcpy(a, p, n);
    a[n] = 0;
    size = strtoul(a, &e, 10);
    if (*e != ',') {
        return;
    }
    baud = strtoul(e + 1, &e, 10);
    if (*e != ',' || !size) {
        return;
    }
    g_queue_clear_full(&t->lineq, (GDestroyNotify)g_byte_array_unref);
    t->lineq_bytes = 0;
    t->run = -1;
    t->nstack = 0;
    t->ok = false;                               /* nothing of the old program runs or is drawn now */
    timer_del(t->wake);
    t->dl_size = size;
    t->dl_got = t->dl_block = 0;
    t->dl_resume = resume;
    if (size > room) {
        t->dl = DL_STOPPED;                      /* "too large for destination": the panel stops, with no reply */
        sim_dl_screen(t, true);
        return;
    }
    t->dl = DL_STARTING;
    if (baud) {
        t->baud = baud;
    }
    memset(t->m->flash + TJC_FLASH_PROGRAM, 0xff, MIN(ROUND_UP(size, 4096), room));
    tjc_flash_changed(t->m);
    sim_dl_screen(t, true);
    timer_mod(t->dl_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 250 * SCALE_MS);
}

static void sim_dl_ready(void *opaque)
{
    TjcSim *t = opaque;
    uint8_t ack = 0x05;

    if (t->dl == DL_STARTING) {
        t->dl = DL_BLOCKS;
        sim_out(t, &ack, 1);
    }
}

/* a byte of the program: written as it is; at the end of each block 05 (whmi-wris: 08 and a resume offset of 0
 * after the first); the first block's model checked, the whole program after the last, then the panel restarts */
static void sim_dl_byte(TjcSim *t, uint8_t c)
{
    static const uint8_t ack = 0x05, resume[5] = { 0x08, 0, 0, 0, 0 };
    const uint8_t *prog = t->m->flash + TJC_FLASH_PROGRAM;

    t->m->flash[TJC_FLASH_PROGRAM + t->dl_got++] = c;
    if (++t->dl_block < 4096 && t->dl_got < t->dl_size) {
        return;
    }
    t->dl_block = 0;
    tjc_flash_changed(t->m);
    if (t->dl_got <= 4096) {
        const char *model = t->m->model ? t->m->model : TJC_DEFAULT_MODEL;
        uint32_t want = sim_crc_bytes(0xffffffff, (const uint8_t *)model, strlen(model) - 1);

        if (t->dl_got < 50 || want != (lduw_le_p(prog + 46) | (uint32_t)lduw_le_p(prog + 48) << 16)) {
            t->dl = DL_STOPPED;                  /* a program for another model: the panel stops */
            sim_dl_screen(t, false);
            return;
        }
    }
    sim_dl_screen(t, false);
    if (t->dl_resume && t->dl_got <= 4096) {
        sim_out(t, resume, sizeof(resume));
    } else {
        sim_out(t, &ack, 1);
    }
    if (t->dl_got < t->dl_size) {
        return;
    }
    sim_reload(t);
    if (!t->ok) {
        t->dl = DL_STOPPED;                      /* the program's checks fail: it stays on its error screen */
        sim_dl_screen(t, false);
        return;
    }
    t->dl = DL_NONE;
    sim_flush_eeprom(t);
    sim_restart(t);
}

static int in_rest(SimCall *c)
{
    sim_flush_eeprom(c->t);
    sim_restart(c->t);
    return SIM_OK;
}

static int in_ref_stop(SimCall *c)
{
    c->t->ref_stopped = true;
    return SIM_OK;
}

static int in_ref_star(SimCall *c)
{
    TjcSim *t = c->t;

    t->ref_stopped = false;
    for (unsigned i = 1; i < t->nobj; i++) {        /* what changed meanwhile is erased now, then drawn */
        if ((sim_state(t, i) & (ST_PENDING | ST_DRAWN)) == (ST_PENDING | ST_DRAWN)) {
            sim_set_state(t, i, 0, ST_PENDING);
            sim_invalidate(t, i);
        }
    }
    sim_redraw(t);
    return SIM_OK;
}

static int in_com_stop(SimCall *c)
{
    c->t->com_stopped = true;
    return SIM_OK;
}

static int in_com_star(SimCall *c)
{
    c->t->com_stopped = false;
    return SIM_OK;
}

/* the instructions: name, compiled token (index, table; 0xff: not known), arguments (-1: the raw text), and whether
 * the instruction sends its own output (no success reply) */
static const struct {
    const char *name;
    uint8_t idx, tbl;
    int8_t nargs;
    bool own;
    SimFn fn;
} sim_insns[] = {
    { "i", 0x00, 4, 4, true, in_if },
    { "vis", 0x05, 4, 2, false, in_vis },
    { "tsw", 0x09, 4, 2, false, in_tsw },
    { "page", 0x0c, 4, 1, false, in_page },
    { "repo", 0x11, 4, 2, false, in_repo },
    { "wepo", 0x12, 4, 2, false, in_wepo },
    { "init", 0x1f, 4, 1, false, in_init },
    { "covx", 0x27, 4, 4, false, in_covx },
    { "click", 0x00, 8, 2, false, in_click },
    { "btlen", 0x02, 8, 2, false, in_btlen },
    { "printh", 0x0f, 8, -1, true, in_printh },
    { "prints", 0x16, 8, 2, true, in_prints },
    { "doevents", 0x30, 8, 0, false, in_doevents },
    { "ref", 0xff, 0, 1, false, in_ref },
    { "get", 0xff, 0, 1, true, in_get },
    { "sendme", 0xff, 0, 0, true, in_sendme },
    { "print", 0xff, 0, 1, true, in_print },
    { "cls", 0xff, 0, 1, false, in_cls },
    { "fill", 0xff, 0, 5, false, in_fill },
    { "pic", 0xff, 0, 3, false, in_pic },
    { "xstr", 0xff, 0, 11, false, in_xstr },
    { "delfile", 0xff, 0, 1, false, in_delfile },
    { "twfile", 0xff, 0, 2, true, in_twfile },
    { "rest", 0xff, 0, 0, true, in_rest },
    { "ref_stop", 0xff, 0, 0, false, in_ref_stop },
    { "ref_star", 0xff, 0, 0, false, in_ref_star },
    { "com_stop", 0xff, 0, 0, false, in_com_stop },
    { "com_star", 0xff, 0, 0, false, in_com_star },
};

/* an assignment or a method call: X=e, X+=e, X-=e, X*=e, X/=e, X++, X--, X(args) */
static int sim_assignment(TjcSim *t, SimSrc *s)
{
    SimRef r;
    SimVal *v = g_new(SimVal, 1), *cur;
    bool isref;
    int err = sim_operand(t, s, &r, v, &isref);
    uint8_t op;

    if (err != SIM_OK || !isref) {
        g_free(v);
        return err != SIM_OK ? err : 0x1a;
    }
    if (s->p >= s->end) {
        g_free(v);
        return 0x00;                             /* a name and nothing to do with it: not an instruction */
    }
    op = *s->p;
    if (op == '(') {
        /* a method: ColPic's write (156: append a string to its buffer) and close (157: empty it) */
        int chg = sp8(t, r.desc + 19), nargs, owner;
        SimSrc in = { s->p + 1, s->end - 1, s->code }, args[4];

        if (r.kind != REF_ATT || chg < 128 || s->end[-1] != ')') {
            g_free(v);
            return 0x1a;
        }
        nargs = in.p < in.end ? sim_split(&in, args, ARRAY_SIZE(args)) : 0;
        err = SIM_OK;
        owner = sim_owner(t, &r);
        if (owner >= 0) {
            sim_invalidate(t, owner);
        }
        uint32_t blk = sp32(t, r.desc), size = sr32(t, blk + 64), buf = sr32(t, blk + 68);
        if (chg == 156) {
            if (nargs != 1) {
                err = 0x1e;
            } else {
                err = sim_expr(t, &args[0], v);  /* a number is taken and adds nothing, as on the panel */
            }
            if (err == SIM_OK && v->str && size && buf + size <= t->ram_size) {
                uint32_t have = strnlen((const char *)t->ram + buf, size), n = MIN((uint32_t)v->len, size - 1 - have);

                memcpy(t->ram + buf + have, v->s, n);
                t->ram[buf + have + n] = 0;
            }
        } else if (chg == 157) {
            if (nargs) {
                err = 0x1e;
            } else if (size && buf < t->ram_size) {
                t->ram[buf] = 0;
            }
        }
        g_free(v);
        return err;
    }
    if (op == '=') {
        s->p++;
        err = sim_expr(t, s, v);
        if (err == SIM_OK && s->p != s->end) {
            err = 0x1a;
        }
        if (err == SIM_OK) {
            err = sim_write(t, &r, v);
        }
        g_free(v);
        return err;
    }
    cur = g_new(SimVal, 1);
    err = sim_read(t, &r, cur);
    if (err == SIM_OK) {
        if ((op == '+' || op == '-') && s->p + 1 < s->end && s->p[1] == op && s->p + 2 == s->end) {
            if (cur->str) {
                err = 0x1b;
            } else {
                cur->n += op == '+' ? 1 : -1;
                err = sim_write(t, &r, cur);
            }
        } else if (strchr("+-*/%", op) && s->p + 1 < s->end && s->p[1] == '=') {
            s->p += 2;
            err = sim_expr(t, s, v);
            if (err == SIM_OK && s->p != s->end) {
                err = 0x1a;
            }
            if (err == SIM_OK) {
                if (cur->str) {
                    if (op == '+' && v->str) {
                        sim_append(cur, v->s, v->len);
                    } else if ((op == '-' && !v->str) || (op == '+' && !v->str && v->n < 0)) {
                        int drop = op == '-' ? v->n : -v->n, i = cur->len;

                        while (drop-- > 0 && i > 0) {
                            i--;
                            while (i > 0 && (cur->s[i] & 0xc0) == 0x80) {
                                i--;
                            }
                        }
                        cur->len = i;
                        cur->s[i] = 0;
                    } else {
                        err = 0x1b;
                    }
                } else if (v->str) {
                    err = 0x1b;
                } else {
                    uint32_t x = cur->n, y = v->n;

                    switch (op) {
                    case '+': x += y; break;
                    case '-': x -= y; break;
                    case '*': x *= y; break;
                    case '/': x = y ? (uint32_t)((int64_t)(int32_t)x / (int32_t)y) : 0; break;
                    case '%': x = y ? (uint32_t)((int64_t)(int32_t)x % (int32_t)y) : 0; break;
                    }
                    cur->n = x;
                }
                if (err == SIM_OK) {
                    err = sim_write(t, &r, cur);
                }
            }
        } else {
            err = 0x1a;
        }
    }
    g_free(cur);
    g_free(v);
    return err;
}

/* run one statement (compiled or from the line); *own: the instruction sends its own output */
static int sim_exec(TjcSim *t, const uint8_t *p, int n, bool code, bool *own)
{
    SimSrc s = { p, p + n, code };
    SimSrc args[20];
    int k = -1;

    *own = false;
    if (code && n >= 3 && p[0] == 9) {
        for (int i = 0; i < ARRAY_SIZE(sim_insns); i++) {
            if (sim_insns[i].idx == p[1] && sim_insns[i].tbl == p[2]) {
                k = i;
                break;
            }
        }
        if (k < 0) {
            return 0x00;
        }
        s.p += 3;
    } else if (code && n >= 7 && p[0] == 'T' && p[1] == ' ' && p[2] == 3) {
        t->run += (int32_t)ldl_le_p(p + 3);
        return SIM_OK;
    } else if (code && n >= 2 && strchr("LGS", p[0]) && p[1] == ' ') {
        return SIM_OK;                           /* a label: nothing to do */
    } else {
        const uint8_t *e = p;
        bool word = true;

        while (e < p + n && *e != ' ') {
            if (!(g_ascii_islower(*e) || g_ascii_isdigit(*e) || *e == '_' || *e == '`')) {
                word = false;
            }
            e++;
        }
        if (word && e - p >= 1 && e - p <= 8) {
            for (int i = 0; i < ARRAY_SIZE(sim_insns); i++) {
                if ((int)strlen(sim_insns[i].name) == e - p && !memcmp(sim_insns[i].name, p, e - p)) {
                    k = i;
                    break;
                }
            }
            if (k < 0) {
                return 0x00;
            }
            s.p = e < p + n ? e + 1 : e;
        } else {
            return sim_assignment(t, &s);
        }
    }
    SimCall c = { t, args, 0, s, code };
    *own = sim_insns[k].own;
    if (sim_insns[k].nargs >= 0) {
        c.n = sim_split(&s, args, ARRAY_SIZE(args));
        if (c.n != sim_insns[k].nargs) {
            return 0x1e;
        }
    }
    return sim_insns[k].fn(&c);
}

/* the statement at the run position */
static void sim_step(TjcSim *t)
{
    uint32_t at = t->cb + t->run, n = sp32(t, at);
    bool own;
    int err;

    if (n < 2 || n > 4096 || at + 4 + n > t->prog_len) {
        /* the end of a block: what is marked is drawn, then a caller goes on, or a page change waiting is done */
        t->run = -1;
        sim_redraw(t);
        if (t->delay_after > 0) {
            t->delay_until = sim_now_ms(t) + t->delay_after;
            t->delay_after = 0;
        }
        if (t->nstack) {
            t->run = t->stack[--t->nstack];
        } else if (t->next_page >= 0) {
            int pg = t->next_page;

            t->next_page = -1;
            sim_enter_page(t, pg);
        }
        return;
    }
    t->run += 4 + n;
    err = sim_exec(t, t->prog + at + 4, n, true, &own);
    if (err != SIM_OK && err != SIM_SILENT) {
        sim_err_out(t, err);
    }
}

/* one instruction from the line */
static void sim_line_exec(TjcSim *t, GByteArray *ins)
{
    bool own;
    int err;

    if (t->overflow && !t->recmod) {             /* an instruction was lost: said before the next one runs */
        uint8_t o[4] = { 0x24, 0xff, 0xff, 0xff };

        t->overflow = false;
        sim_out(t, o, 4);
    }
    err = sim_exec(t, ins->data, ins->len, false, &own);
    if (err == SIM_SILENT) {
        return;
    }
    if (err != SIM_OK) {
        if (t->bkcmd == 2 || t->bkcmd == 3) {
            sim_reply(t, err);
        }
    } else if (!own && (t->bkcmd == 1 || t->bkcmd == 3)) {
        sim_reply(t, 0x01);
    }
}

/* the `connect` reply, from the factory records: touch kind, model, the firmware's build and tag (those of the panel
 * firmware QIDI's program carries, as the emulated panel reports them), serial number, flash size */
static void sim_connect(TjcSim *t)
{
    const char *model = t->m->model ? t->m->model : TJC_DEFAULT_MODEL;
    g_autofree char *s = g_strdup_printf("comok %d,1793-0,%s,136,10201,%02X%02X%02X%02X%02X%02X%02X%02X,%u-0",
                                         t->m->touch_kind, model, 'S', 'C', 'R', 'I', 'B', 'B', 'L', 'R',
                                         t->m->flash_size);
    uint8_t ff[3] = { 0xff, 0xff, 0xff };

    sim_out(t, s, strlen(s));
    sim_out(t, ff, 3);
}

/* the sums of instructions framed with FE FE FE, by check type: CRC-16 variants (types 1-6), the panel's 32-bit CRC
 * (type 10, compared whole with the 16-bit field), 0 for the rest */
static uint32_t sim_frame_sum(const uint8_t *p, unsigned n, int type)
{
    static const struct { uint16_t init, poly, xorout; bool refl; } k[7] = {
        { 0, 0, 0, false }, { 0xffff, 0x8005, 0, true }, { 0, 0x1021, 0, true }, { 0xffff, 0x1021, 0, false },
        { 0xffff, 0x1021, 0xffff, true }, { 0, 0x1021, 0, false }, { 0, 0x8005, 0, true },
    };

    if (type == 10) {
        return sim_crc_bytes(0xffffffff, p, n);
    }
    if (type < 1 || type > 6) {
        return 0;
    }
    uint16_t c = k[type].init, poly = k[type].poly;
    if (k[type].refl) {
        uint16_t r = 0;

        for (int i = 0; i < 16; i++) {           /* the polynomial, bit-reversed */
            r |= ((poly >> i) & 1) << (15 - i);
        }
        for (unsigned i = 0; i < n; i++) {
            c ^= p[i];
            for (int b = 0; b < 8; b++) {
                c = (c & 1) ? (c >> 1) ^ r : c >> 1;
            }
        }
    } else {
        for (unsigned i = 0; i < n; i++) {
            c ^= p[i] << 8;
            for (int b = 0; b < 8; b++) {
                c = (c & 0x8000) ? (c << 1) ^ poly : c << 1;
            }
        }
    }
    return (uint16_t)(c ^ k[type].xorout);
}

/* instructions that reach a sleeping panel (unless the line wakes it) */
static bool sim_gets_through_sleep(const uint8_t *p, unsigned n)
{
    static const char *const ok[] = { "sleep=0", "get ", "wup=", "print ", "prints ", "printh " };

    for (int i = 0; i < ARRAY_SIZE(ok); i++) {
        size_t l = strlen(ok[i]);

        if (n >= l && !memcmp(p, ok[i], l)) {
            return true;
        }
    }
    return false;
}

/* a byte from the line: instructions end with FF FF FF (or FE FE FE after a check sum); some are handled at once,
 * the rest wait in the receive buffer */
static void sim_line_byte(TjcSim *t, uint8_t c, int64_t at_ns)
{
    bool sum;

    if (t->dl != DL_NONE) {
        if (t->dl == DL_BLOCKS) {
            sim_dl_byte(t, c);
        }
        return;
    }
    if (t->tw_file) {
        sim_tw_byte(t, c, at_ns);
        return;
    }
    if (t->ncur < SIM_LINEBUF * 4) {
        t->cur[t->ncur++] = c;
    } else {
        memmove(t->cur, t->cur + 1, t->ncur - 1);   /* too long: kept only to find its end */
        t->cur[t->ncur - 1] = c;
        t->cur_over = true;
    }
    if (t->ncur < 3 || (c != 0xff && c != 0xfe) || t->cur[t->ncur - 2] != c || t->cur[t->ncur - 3] != c) {
        return;
    }
    sum = c == 0xfe;
    unsigned n = t->ncur - 3;
    const uint8_t *p = t->cur;

    t->ncur = 0;
    t->last_line_ms = sim_now_ms(t);
    if (t->cur_over) {
        t->cur_over = false;
        t->overflow = true;
        return;
    }
    if (sum) {
        if (n < 3 || p[n - 1] < 1 || p[n - 1] > 16 ||
            sim_frame_sum(p, n - 3, p[n - 1]) != (uint32_t)(p[n - 3] | p[n - 2] << 8)) {
            sim_reply(t, 0x09);                  /* whatever bkcmd says */
            return;
        }
        n -= 3;
    } else if (n && p[n - 1] <= 0x10) {
        return;                                  /* would read as a check type: the panel drops it */
    }
    if (t->addr) {
        unsigned a = n >= 2 ? (unsigned)(p[0] | p[1] << 8) : 0;

        if (a != (unsigned)t->addr && a != 0xffff) {
            return;                              /* for another panel on the line */
        }
        p += 2;
        n -= 2;
    }
    if (n >= 7 && !memcmp(p, "connect", 7)) {
        sim_connect(t);
        return;
    }
    if (n > 9 && !memcmp(p, "whmi-wri ", 9)) {
        sim_dl_start(t, p + 9, n - 9, false);
        return;
    }
    if (n > 10 && !memcmp(p, "whmi-wris ", 10)) {
        sim_dl_start(t, p + 10, n - 10, true);
        return;
    }
    if (n == 8 && !memcmp(p, "runmod=", 7) && p[7] >= '0' && p[7] <= '2') {
        uint8_t ok[4] = { 0x01, 0xff, 0xff, 0xff };

        sim_out(t, ok, 4);
        return;
    }
    if (n == 8 && !memcmp(p, "com_stop", 8)) {
        t->com_stopped = true;
        return;
    }
    if (n == 8 && !memcmp(p, "com_star", 8)) {
        t->com_stopped = false;
        return;
    }
    if (!n) {
        return;
    }
    if (t->lineq_bytes + n + 2 > SIM_LINEBUF) {
        t->overflow = true;
        return;
    }
    if (t->asleep) {
        if (t->usup) {
            sim_wake(t, false);
        } else if (!sim_gets_through_sleep(p, n)) {
            return;
        }
    }
    GByteArray *ins = g_byte_array_sized_new(n);
    g_byte_array_append(ins, p, n);
    g_queue_push_tail(&t->lineq, ins);
    t->lineq_bytes += n + 2;
}

static bool sim_any_pending(TjcSim *t)
{
    if (t->page < 0 || t->ref_stopped) {
        return false;
    }
    for (unsigned i = 0; i < t->nobj; i++) {
        uint32_t st = sim_state(t, i);

        if ((st & ST_PENDING) && (i == 0 || (st & (ST_VIS | ST_VISUAL)) == (ST_VIS | ST_VISUAL))) {
            return true;
        }
    }
    return false;
}

/* start one due timer: its code runs */
static bool sim_timer_due(TjcSim *t)
{
    int64_t now = sim_now_ms(t);

    for (int i = 0; i < t->ntimers; i++) {
        SimTimer *tm = &t->timers[i];

        if (now > tm->due) {
            tm->due = now + tm->period;
            if (tm->inertia) {
                SimTimer x = *tm;

                memmove(tm, tm + 1, (t->ntimers - i - 1) * sizeof(*tm));
                if (sim_inertia_tick(t, &x)) {
                    t->timers[t->ntimers - 1] = x;   /* the order kept round, as for timers */
                } else {
                    t->ntimers--;
                }
                return true;
            }
            t->run = sim_event(t, tm->id, EV_TIMER);
            if (t->run >= 0) {
                /* the next due timer is looked at after this one; keep the order round */
                SimTimer x = *tm;

                memmove(tm, tm + 1, (t->ntimers - i - 1) * sizeof(*tm));
                t->timers[t->ntimers - 1] = x;
                return true;
            }
        }
    }
    return false;
}

/* on each 16 ms redraw tick, before the redraw pass: the animations playing whose due time has passed are marked for
 * redraw (drawing them moves them on); the next tick one is due at, or -1 */
static int64_t sim_anim_tick(TjcSim *t, bool mark)
{
    int64_t now = sim_now_ms(t), soonest = -1;

    for (int i = 0; i < t->nanim; i++) {
        SimAnim *a = &t->anims[i];

        if (a->due < 0 || sr8(t, t->mem[a->id] + 58) != 1) {
            continue;
        }
        if (mark && now > a->due && t->page_drawn) {
            sim_invalidate(t, a->id);
        }
        int64_t at = (MAX(a->due, now) / SIM_SCREEN_TICK_MS + 1) * SIM_SCREEN_TICK_MS;
        soonest = soonest < 0 ? at : MIN(soonest, at);
    }
    return soonest;
}

/* everything the panel has to do now, in its order: code, then the line, then drawing and timers */
static void sim_pump(TjcSim *t)
{
    int budget = 100000;
    int64_t next = -1, anim, now;

    if (t->pumping || !t->ok || !t->booted) {
        return;
    }
    t->pumping = true;
    now = sim_now_ms(t);                         /* the panel's clock moves in 4 ms steps: once a pump will do */
    while (budget-- > 0) {
        if (t->delay_until) {
            if (now < t->delay_until) {
                next = t->delay_until;
                break;
            }
            t->delay_until = 0;
        }
        if (t->run >= 0) {
            sim_step(t);
            continue;
        }
        if (!t->com_stopped && !g_queue_is_empty(&t->lineq)) {
            GByteArray *ins = g_queue_pop_head(&t->lineq);

            t->lineq_bytes -= ins->len + 2;
            sim_line_exec(t, ins);
            g_byte_array_unref(ins);
            continue;
        }
        /* idle: what is marked is drawn, at most once a screen tick; timers only when nothing waits to be drawn */
        if (t->asleep) {
            break;                               /* asleep: only the line (filtered) and touches */
        }
        /* idle: the redraw pass runs once in each 16 ms window of the panel's clock (its flag is used up whether or
         * not anything waits to be drawn); then at most one due timer starts */
        sim_stext_poll(t, now);
        if (t->run >= 0) {
            continue;                            /* its slide code */
        }
        int64_t tick = now / SIM_SCREEN_TICK_MS;
        if (tick != t->last_draw_tick) {
            t->last_draw_tick = tick;
            sim_anim_tick(t, true);
            sim_redraw(t);
            if (t->run >= 0) {
                continue;                        /* an animation's play-finished code */
            }
        } else if (sim_any_pending(t)) {
            next = (tick + 1) * SIM_SCREEN_TICK_MS;
        }
        if (sim_timer_due(t)) {
            continue;
        }
        if (t->eep_dirty && t->eep_flush_due && now >= t->eep_flush_due) {
            t->eep_flush_due = 0;
            sim_flush_eeprom(t);
        }
        if (!t->asleep && ((t->thsp && now - t->last_touch_ms >= t->thsp * 1000LL) ||
                           (t->ussp && now - t->last_line_ms >= t->ussp * 1000LL))) {
            uint8_t b[4] = { 0x86, 0xff, 0xff, 0xff };

            sim_sleep(t);
            sim_out(t, b, 4);
        }
        anim = sim_anim_tick(t, false);
        if (anim >= 0) {
            next = next < 0 ? anim : MIN(next, anim);
        }
        break;
    }
    if (budget <= 0) {
        next = sim_now_ms(t) + 1;                /* code that runs on and on: go on in a moment */
    }
    for (int i = 0; i < t->ntimers && !t->asleep; i++) {
        int64_t due = t->timers[i].due + SIM_TICK_MS - t->timers[i].due % SIM_TICK_MS;

        next = next < 0 ? due : MIN(next, due);
    }
    if (t->eep_dirty && t->eep_flush_due) {
        next = next < 0 ? t->eep_flush_due : MIN(next, t->eep_flush_due);
    }
    if (t->st_id >= 0 && t->tdown) {
        int64_t poll = (sim_now_ms(t) / SIM_TOUCH_POLL_MS + 1) * SIM_TOUCH_POLL_MS;

        next = next < 0 ? poll : MIN(next, poll);
    }
    if (!t->asleep && (t->thsp || t->ussp)) {
        int64_t a = t->thsp ? t->last_touch_ms + t->thsp * 1000LL : INT64_MAX;
        int64_t b = t->ussp ? t->last_line_ms + t->ussp * 1000LL : INT64_MAX;

        next = next < 0 ? MIN(a, b) : MIN(next, MIN(a, b));
    }
    if (next >= 0) {
        timer_mod(t->wake, t->boot_ns + next * SCALE_MS);
    } else {
        timer_del(t->wake);
    }
    t->pumping = false;
}
