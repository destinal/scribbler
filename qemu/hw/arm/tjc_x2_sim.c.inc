/*
 * TJC X2 panel, simulated: no processor and no panel firmware. The screen program (.tft) in the panel's flash is read
 * and run by our own code: its pages and components drawn, its compiled event code interpreted, the instructions on
 * its line answered. Included by tjc_x2.c, which starts it with -M tjc-x2,sim=on (SCRIBBLER_TJC_SIM=1 does the same).
 *
 * Written from a specification in our own words (a clean-room split: one job described the panel's behaviour, this
 * code was written from that description and from watching the emulated panel), not from TJC's code or editor. Nothing
 * of TJC's or QIDI's is in this file or the two it includes.
 *
 * What it shares with the emulated panel (tjc_x2.c): the flash file (screen-flash.bin, the program at 0x160000, the
 * EEPROM at 0x140000/0x150000, the settings blocks), the factory records (for `connect`), the line with its timed queue
 * at the panel's baud, the graphic console (VNC, screendumps) and QEMU's pointer as the touch screen.
 *
 *   tjc_x2_sim.c.inc       the program file's tables, panel memory, the machine's glue (this file)
 *   tjc_x2_sim_draw.c.inc  pixels: pictures, fonts, text, each component type, the erase and redraw rules
 *   tjc_x2_sim_code.c.inc  the compiled code and the line: values, expressions, instructions, replies, timers, EEPROM
 *
 * Cost: it only works when something happens (a byte on its line, a timer of the page, a touch); it redraws what an
 * instruction changed and hands the console only the rectangle that changed.
 */

#define SIM_W           800
#define SIM_H           480
#define SIM_MAXOBJ      256
#define SIM_LINEBUF     4096             /* the panel's receive buffer: each instruction takes its length + 2 */
#define SIM_STACK       7                /* saved run positions (`click` from code) */
#define SIM_NTIMERS     16
#define SIM_PICCACHE    32
#define SIM_STRMAX      4096             /* the longest string value handled at once */
#define SIM_BOOT_NS     (2600LL * SCALE_MS) /* power-on to the program's start, as the emulated panel takes */
#define SIM_TICK_MS     4                /* the panel's millisecond counter moves in 4 ms steps */
#define SIM_TOUCH_POLL_MS 32             /* the touch controller is polled every 32 ms (SPEC 7.6) */
#define SIM_EEP_FLUSH_MS 1024
#define SIM_FLASH_EEPROM 0x140000        /* two copies, 64 KiB apart: 1024 bytes and a check word each */
#define SIM_JPEG_BUFFER 1245184          /* the panel's buffer for a decoded external picture (1024 x 608 x 2) */
#define SIM_RX_EVENT_NS (1 * SCALE_MS)   /* line bytes are taken at most this often (each at its own time) */
#define SIM_SCREEN_TICK_MS 16            /* idle redraws: at most one in each of these */

/* state bits of a component (byte 3 of its block) */
#define ST_VIS          0x01
#define ST_TOUCH        0x02
#define ST_PENDING      0x04
#define ST_DRAWN        0x08
#define ST_VISUAL       0x10
#define ST_EVENTS       0x20

/* component types */
enum {
    TY_SLIDER = 1, TY_GMOV = 2, TY_TOUCHCAP = 5, TY_TIMER = 51, TY_VAR = 52, TY_NUMBER = 54, TY_RADIO = 57,
    TY_EXPIC = 60, TY_SLTEXT = 62, TY_COLPIC = 70, TY_BUTTON = 98, TY_PROGRESS = 106, TY_HOTSPOT = 109,
    TY_PICTURE = 112, TY_CROP = 113, TY_TEXT = 116, TY_PAGE = 121,
};

/* event slots in a component's record */
enum { EV_PRESS = 2, EV_RELEASE = 3, EV_TIMER = 4, EV_SLIDE = 4, EV_EXIT = 5, EV_PLAYED = 5 };

typedef struct SimRect {
    int x, y, w, h;
} SimRect;

typedef struct SimPic {
    uint32_t key;                       /* the picture's table entry in the program; 0 = free */
    int w, h;
    uint16_t *px;
    uint8_t *alpha;                     /* NULL: opaque */
    uint64_t used;
} SimPic;

typedef struct SimFont {
    bool ok, utf8;
    int kind, height;
    uint32_t count, index;              /* index: where its index starts in the program */
    bool units8;
} SimFont;

typedef struct SimTimer {
    int id;                             /* the timer component on the page (or the sliding text coasting) */
    int64_t due;                        /* in the panel's millisecond counter */
    uint32_t period;
    bool inertia;                       /* a sliding text's inertia entry (SPEC 7.6), not a timer */
    int v;                              /* its speed, pixels a tick */
} SimTimer;

typedef struct SimAnim {
    int id;
    int64_t start;                      /* the panel's clock (ms) at position 0: the position is computed from it */
    int frame;                          /* the frame drawn; the frame count: past the end (the last one is drawn) */
    int64_t due;                        /* when it is to be drawn again (ms), or -1 */
    int en;                             /* `en` as last handled */
} SimAnim;

/* a file in the panel's RAM file system (thumbnails written with twfile) */
typedef struct SimFile {
    char name[256];
    GByteArray *data;
    uint16_t *px;                       /* decoded once, when first drawn */
    int w, h;
    bool decoded, too_big;
} SimFile;

typedef struct TjcSim {
    TjcX2 *m;
    const uint8_t *prog;                /* the screen program in the flash */
    uint32_t prog_len;
    bool ok, booted;
    /* the program's tables (offsets in the program) */
    uint32_t cb, pages_at, objs_at, pics_at, anims_at, fonts_at, desc_at, gvars_at, main_at;
    unsigned npages, nobjs, npics, nanims, nfonts, ngvars;
    uint32_t gimg_at, gimg_len, pnames_at, npnames, anames_at, nanames;
    /* panel memory: the global region, then the page's */
    uint8_t *ram;
    uint32_t ram_size, page_base;
    /* the page shown */
    int page;
    unsigned nobj;
    uint32_t first;                     /* its first object in the objects table */
    uint32_t mem[SIM_MAXOBJ];           /* each component's block in panel memory */
    uint8_t layer[SIM_MAXOBJ];
    uint32_t page_desc, start_code, names_at, nnames;
    bool page_drawn, bg_snap;
    bool always_redraw;                 /* SCRIBBLER_TJC_SIM_REDRAW=all: never skip an unchanged redraw (to check) */
    bool screen_unsure;                 /* since the page was last drawn: direct drawing (cls, fill, pic, xstr), or a
                                         * write that reached a shown component's memory through another page's name */
    int bg_pic;                         /* the picture in bg (page sta 2), -1 none */
    int bg_colour;
    /* pixels */
    uint16_t *fb, *bg;                  /* the screen, the page background */
    int dx0, dy0, dx1, dy1;             /* the changed rectangle, inclusive (dx0 > dx1: none) */
    int aph;                            /* the opacity of what is being drawn */
    SimRect clip;
    SimPic pics[SIM_PICCACHE];
    uint64_t pic_clock;
    SimFont fonts[8];
    /* code */
    int64_t run;                        /* code-relative position of the next statement, -1: none */
    int64_t stack[SIM_STACK];
    int nstack;
    int next_page;                      /* a page change waiting for the exit code, -1: none */
    bool pumping, ref_stopped, com_stopped;
    /* the line */
    uint8_t *cur;
    unsigned ncur;
    bool cur_over;
    GQueue lineq;                       /* complete instructions (GByteArray) */
    unsigned lineq_bytes;
    bool overflow;
    int bkcmd, recmod, dim, dims, sendxy, spax, spay, addr;
    /* sleep: thsp/ussp seconds without touch/line before sleeping, thup/usup wake by touch/line, wup the page then */
    bool asleep;
    int thsp, ussp, thup, usup, wup;
    int64_t last_touch_ms, last_line_ms, slept_at;
    int64_t last_draw_tick;             /* the screen tick of the last idle redraw */
    int64_t delay_until;                /* `delay=`: nothing runs before this (ms); 0: none */
    int32_t delay_after;                /* a `delay=` from code, to be waited at the block's end */
    uint32_t baud;
    /* timers, animations */
    SimTimer timers[SIM_NTIMERS];
    int ntimers;
    SimAnim anims[32];                  /* at most 32 animations a page take part */
    int nanim;
    QEMUTimer *wake, *boot_timer, *rx_timer;
    int64_t boot_ns;
    int64_t eep_flush_due;
    /* EEPROM */
    uint8_t eep[1024];
    bool eep_loaded, eep_dirty;
    /* the RAM file system and a twfile transfer in progress */
    GPtrArray *files;
    uint32_t fs_size;
    SimFile *tw_file;                   /* not NULL: the line carries packets */
    uint32_t tw_size, tw_got, tw_next;
    uint8_t tw_hdr[12];
    unsigned tw_hlen, tw_dlen, tw_dgot;
    uint8_t *tw_buf;
    int64_t tw_last_ns;
    /* touch */
    int touch_cap, pressed;
    bool tdown;
    int tx, ty;
    /* the sliding text being dragged (-1: none): the touch's y at the press or the last step that moved, the
     * smoothed speed, the 32 ms poll last served */
    int st_id, st_last, st_speed;
    int64_t st_poll;
    /* a program download (`whmi-wri`): DL_* state, its size, the bytes taken, the bytes of the block being taken */
    int dl;
    bool dl_resume;
    uint32_t dl_size, dl_got, dl_block;
    QEMUTimer *dl_timer;
} TjcSim;

enum { DL_NONE, DL_STARTING, DL_BLOCKS, DL_STOPPED };

/* ---- the program file */

static inline uint32_t sp8(TjcSim *t, uint32_t o)
{
    return o < t->prog_len ? t->prog[o] : 0;
}

static inline uint32_t sp16(TjcSim *t, uint32_t o)
{
    return o + 2 <= t->prog_len ? lduw_le_p(t->prog + o) : 0;
}

static inline int32_t sps16(TjcSim *t, uint32_t o)
{
    return (int16_t)sp16(t, o);
}

static inline uint32_t sp32(TjcSim *t, uint32_t o)
{
    return o + 4 <= t->prog_len ? ldl_le_p(t->prog + o) : 0;
}

/* the panel's CRC (an STM32-style unit fed one byte per word): MSB first, 0x04C11DB7, from 0xFFFFFFFF, no final XOR */
static uint32_t sim_crc_bytes(uint32_t c, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int b = 0; b < 32; b++) {
            c = (c & 0x80000000u) ? (c << 1) ^ 0x04c11db7 : c << 1;
        }
    }
    return c;
}

/* a name's hash: page and component names zero-padded to 14 bytes (longer ones never match), others as they are */
static uint32_t sim_name_hash(const uint8_t *s, size_t n, bool pad)
{
    uint8_t b[14] = { 0 };

    if (!pad) {
        return sim_crc_bytes(0xffffffff, s, n);
    }
    if (n > 14) {
        return 0;
    }
    memcpy(b, s, n);
    return sim_crc_bytes(0xffffffff, b, 14);
}

/* a sorted {u32 hash, u16 id} table: the id, or -1 */
static int sim_table_find(TjcSim *t, uint32_t at, uint32_t n, uint32_t h)
{
    int lo = 0, hi = (int)n - 1;

    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t v = sp32(t, at + 6 * mid);

        if (v == h) {
            return sp16(t, at + 6 * mid + 4);
        }
        if (v < h) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return -1;
}

/* the attribute-name number of a name, or -1 */
static int sim_att_number(TjcSim *t, const uint8_t *s, size_t n)
{
    uint32_t h = sim_name_hash(s, n, false);

    for (uint32_t i = 0; i < t->nanames; i++) {
        if (sp32(t, t->anames_at + 4 * i) == h) {
            return i;
        }
    }
    return -1;
}

static bool sim_parse(TjcSim *t)
{
    const uint8_t *p = t->prog;
    uint8_t h2[76];
    uint32_t key, len = ldl_le_p(p + 60);
    uint32_t model_crc;
    const char *model = t->m->model ? t->m->model : TJC_DEFAULT_MODEL;

    t->prog_len = MIN((len + 3) & ~3u, t->m->flash_size - TJC_FLASH_PROGRAM);
    if (p[3] != 'T' || t->prog_len < 0x20000 + 144 ||
        sim_crc_bytes(0xffffffff, p, 196) != ldl_le_p(p + 196) ||
        sim_crc_bytes(0xffffffff, p + 0xc8, 196) != ldl_le_p(p + 0xc8 + 196)) {
        warn_report("tjc-x2 (simulated): the flash holds no screen program whose check values hold");
        return false;
    }
    /* the model check: the program's model CRC is that of the panel's model without its last letter */
    model_crc = sim_crc_bytes(0xffffffff, (const uint8_t *)model, strlen(model) - 1);
    if (model_crc != (lduw_le_p(p + 46) | (uint32_t)lduw_le_p(p + 48) << 16)) {
        warn_report("tjc-x2 (simulated): the screen program is not for a %s", model);
        return false;
    }
    key = sim_crc_bytes(sim_crc_bytes(0xffffffff, (const uint8_t *)"A678ert", 7), p + 46, 4);
    for (int i = 0; i < 76; i++) {
        h2[i] = p[0xc8 + i] ^ (key >> (8 * (i % 4)));
    }
    t->cb = ldl_le_p(h2 + 20);
    t->gvars_at = t->cb + ldl_le_p(h2 + 4);
    t->ngvars = ldl_le_p(h2 + 8);
    t->desc_at = t->cb + ldl_le_p(h2 + 12);
    t->pages_at = ldl_le_p(h2 + 24);
    t->objs_at = ldl_le_p(h2 + 28);
    t->pics_at = ldl_le_p(h2 + 32);
    t->anims_at = ldl_le_p(h2 + 36);
    t->fonts_at = ldl_le_p(h2 + 48);
    t->main_at = ldl_le_p(h2 + 52);
    t->npages = lduw_le_p(h2 + 56);
    t->nobjs = lduw_le_p(h2 + 58);
    t->npics = lduw_le_p(h2 + 60);
    t->nanims = lduw_le_p(h2 + 62);
    t->nfonts = MIN(lduw_le_p(h2 + 68), ARRAY_SIZE(t->fonts));
    if (ldl_le_p(h2 + 16) != 0x20000 || t->cb >= t->prog_len || t->pages_at + 16 * t->npages > t->prog_len ||
        t->objs_at + 206 * t->nobjs > t->prog_len || !t->npages) {
        warn_report("tjc-x2 (simulated): the screen program's tables are not where its header says");
        return false;
    }
    /* the code area's data directory: global memory image, page names, attribute names */
    uint32_t dir = t->cb + 4;
    t->gimg_at = dir + sp32(t, dir + 4 + 8);
    t->gimg_len = sp32(t, dir + 4 + 12);
    t->pnames_at = dir + sp32(t, dir + 4 + 16);
    t->npnames = sp32(t, dir + 4 + 20) / 6;
    t->anames_at = dir + sp32(t, dir + 4 + 24);
    t->nanames = sp32(t, dir + 4 + 28) / 4;
    if (t->gimg_len < 4 || t->gimg_at + t->gimg_len > t->prog_len) {
        return false;
    }
    t->page_base = t->gimg_len + sp32(t, t->gimg_at + t->gimg_len - 4);
    uint32_t most = 0;
    for (unsigned n = 0; n < t->npages; n++) {
        uint32_t at = t->cb + sp32(t, t->pages_at + 16 * n + 4);
        uint32_t img = at + 4 + sp32(t, at), ilen = sp32(t, img);

        if (ilen >= 4) {
            most = MAX(most, ilen + sp32(t, img + 4 + ilen - 4));
        }
    }
    if (t->page_base > 64 * MiB || most > 64 * MiB) {
        return false;
    }
    t->ram_size = t->page_base + most + 16;
    for (unsigned i = 0; i < t->nfonts; i++) {
        uint32_t f = t->fonts_at + 44 * i;
        SimFont *fo = &t->fonts[i];

        fo->utf8 = sp8(t, f + 4) == 24 && sp8(t, f + 8);
        fo->kind = sp8(t, f + 5);
        fo->height = sp8(t, f + 7);
        fo->count = sp32(t, f + 12);
        fo->index = t->fonts_at + sp32(t, f + 24) + sp8(t, f + 17);
        fo->units8 = sp8(t, f + 33) == 1;
        fo->ok = fo->height > 0 && fo->count > 0 && fo->index < t->prog_len;
    }
    return true;
}

/* ---- panel memory and the components of the page shown */

static inline uint32_t sr8(TjcSim *t, uint32_t a)
{
    return a < t->ram_size ? t->ram[a] : 0;
}

static inline uint32_t sr16(TjcSim *t, uint32_t a)
{
    return a + 2 <= t->ram_size ? lduw_le_p(t->ram + a) : 0;
}

static inline uint32_t sr32(TjcSim *t, uint32_t a)
{
    return a + 4 <= t->ram_size ? ldl_le_p(t->ram + a) : 0;
}

static inline void sw8(TjcSim *t, uint32_t a, uint32_t v)
{
    if (a < t->ram_size) {
        t->ram[a] = v;
    }
}

static inline void sw16(TjcSim *t, uint32_t a, uint32_t v)
{
    if (a + 2 <= t->ram_size) {
        stw_le_p(t->ram + a, v);
    }
}

static inline void sw32(TjcSim *t, uint32_t a, uint32_t v)
{
    if (a + 4 <= t->ram_size) {
        stl_le_p(t->ram + a, v);
    }
}

/* a zero-terminated string in panel memory (NULL if its address is not) */
static const uint8_t *sr_str(TjcSim *t, uint32_t a)
{
    return a < t->ram_size ? t->ram + a : NULL;
}

/* component `id` of the page shown: its record in the objects table, its block, type, state */
static inline uint32_t sim_rec(TjcSim *t, int id)
{
    return t->objs_at + 206 * (t->first + id);
}

static inline int sim_type(TjcSim *t, int id)
{
    return sp8(t, sim_rec(t, id));
}

static inline uint32_t sim_state(TjcSim *t, int id)
{
    return sr8(t, t->mem[id] + 3);
}

static inline void sim_set_state(TjcSim *t, int id, uint32_t set, uint32_t clear)
{
    sw8(t, t->mem[id] + 3, (sim_state(t, id) | set) & ~clear);
}

static SimRect sim_rect(TjcSim *t, int id)
{
    uint32_t b = t->mem[id];

    return (SimRect){ (int16_t)sr16(t, b + 40), (int16_t)sr16(t, b + 42), (int16_t)sr16(t, b + 44),
                      (int16_t)sr16(t, b + 46) };
}

/* the code-relative address of an event of a component, or -1 */
static int64_t sim_event(TjcSim *t, int id, int slot)
{
    uint32_t a = sp32(t, sim_rec(t, id) + 4 + 4 * slot);

    return a == 0xffffffff ? -1 : a;
}

/* the page's start-up code: after its name table and its memory image */
static uint32_t sim_page_area(TjcSim *t, int page, uint32_t *names, uint32_t *nnames, uint32_t *img, uint32_t *ilen)
{
    uint32_t at = t->cb + sp32(t, t->pages_at + 16 * page + 4);

    *names = at + 4;
    *nnames = sp32(t, at) / 6;
    at += 4 + sp32(t, at);
    *img = at + 4;
    *ilen = sp32(t, at);
    return at + 4 + *ilen - t->cb;
}

static void sim_dirty(TjcSim *t, int x, int y, int w, int h);

static void sim_file_free(gpointer p)
{
    SimFile *f = p;

    g_byte_array_unref(f->data);
    g_free(f->px);
    g_free(f);
}

static SimFile *sim_file(TjcSim *t, const char *name)
{
    for (unsigned i = 0; i < t->files->len; i++) {
        SimFile *f = g_ptr_array_index(t->files, i);

        if (!strcmp(f->name, name)) {
            return f;
        }
    }
    return NULL;
}
static void sim_flush_eeprom(TjcSim *t);
static void sim_pump(TjcSim *t);
static void sim_restart(TjcSim *t);
static void sim_out(TjcSim *t, const void *p, size_t n);
static void sim_anim_drawn(TjcSim *t, int id);
static bool sim_anim_moved(TjcSim *t, int id);

#include "tjc_x2_sim_jpeg.c.inc"
#include "tjc_x2_sim_draw.c.inc"
#include "tjc_x2_sim_code.c.inc"

/* ---- the machine's side: line, console, timers, power-on */

static void sim_out(TjcSim *t, const void *p, size_t n)
{
    if (n) {
        qemu_chr_fe_write_all(&t->m->uart[0].chr, p, n);
    }
}

static void sim_dirty(TjcSim *t, int x, int y, int w, int h)
{
    int x1 = MIN(x + w - 1, SIM_W - 1), y1 = MIN(y + h - 1, SIM_H - 1);

    x = MAX(x, 0);
    y = MAX(y, 0);
    if (x > x1 || y > y1) {
        return;
    }
    if (t->dx0 > t->dx1) {
        t->dx0 = x;
        t->dy0 = y;
        t->dx1 = x1;
        t->dy1 = y1;
        return;
    }
    t->dx0 = MIN(t->dx0, x);
    t->dy0 = MIN(t->dy0, y);
    t->dx1 = MAX(t->dx1, x1);
    t->dy1 = MAX(t->dy1, y1);
}

/* the console asks for the picture (a VNC client's refresh, a screendump): only what changed is handed over, each
 * RGB565 pixel widened by repeating its top bits, as the emulated panel's display does */
static bool sim_gfx_update(void *opaque)
{
    TjcSim *t = ((TjcX2 *)opaque)->sim;
    DisplaySurface *surf = qemu_console_surface(t->m->con);

    if (!surf || surface_width(surf) != SIM_W || surface_height(surf) != SIM_H) {
        qemu_console_resize(t->m->con, SIM_W, SIM_H);
        surf = qemu_console_surface(t->m->con);
        t->dx0 = t->dy0 = 0;
        t->dx1 = SIM_W - 1;
        t->dy1 = SIM_H - 1;
    }
    if (t->dx0 > t->dx1) {
        return true;
    }
    for (int y = t->dy0; y <= t->dy1; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)surface_data(surf) + y * surface_stride(surf));
        const uint16_t *src = t->fb + y * SIM_W;

        for (int x = t->dx0; x <= t->dx1; x++) {
            uint32_t v = src[x];

            row[x] = px_expand(v >> 11, 5) << 16 | px_expand((v >> 5) & 0x3f, 6) << 8 | px_expand(v & 0x1f, 5);
        }
    }
    qemu_console_update(t->m->con, t->dx0, t->dy0, t->dx1 - t->dx0 + 1, t->dy1 - t->dy0 + 1);
    t->dx0 = 1;
    t->dx1 = 0;
    return true;
}

static void sim_gfx_invalidate(void *opaque)
{
    TjcSim *t = ((TjcX2 *)opaque)->sim;

    sim_dirty(t, 0, 0, SIM_W, SIM_H);
}

static const GraphicHwOps sim_gfx_ops = {
    .invalidate = sim_gfx_invalidate,
    .gfx_update = sim_gfx_update,
};

/* bytes from the line, each at its own time (tjc_x2.c's timed queue): taken here instead of by a UART's FIFO */
static void sim_line_in(TjcX2 *s)
{
    TjcSim *t = s->sim;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    bool took = false;

    for (int i = 0; i < 2; i++) {
        TjcUart *u = &s->uart[i];

        while (u->lq_count && u->lq_at[u->lq_head] <= now) {
            uint8_t c = u->lq[u->lq_head];

            u->lq_head = (u->lq_head + 1) % sizeof(u->lq);
            u->lq_count--;
            took = true;
            if (i == 0 && t->booted) {
                sim_line_byte(t, c, u->lq_at[(u->lq_head + sizeof(u->lq) - 1) % sizeof(u->lq)]);
            }
        }
        if (took) {
            qemu_chr_fe_accept_input(&u->chr);
        }
        if (u->lq_count && !timer_pending(u->rx_timer)) {
            timer_mod(u->rx_timer, MAX(u->lq_at[u->lq_head], now + SIM_RX_EVENT_NS));
        }
    }
    if (took) {
        sim_pump(t);
    }
}

static uint32_t sim_line_baud(TjcX2 *s)
{
    return s->sim->baud;
}

static void sim_wake_timer(void *opaque)
{
    sim_pump(opaque);
}

/* power-on, `rest`, a watchdog restart: the program starts from the beginning (the RAM file system is lost) */
static void sim_boot(void *opaque)
{
    TjcSim *t = opaque;

    t->booted = true;
    if (!t->ok) {
        return;
    }
    memset(t->ram, 0, t->ram_size);
    memcpy(t->ram, t->prog + t->gimg_at, t->gimg_len);
    t->page = -1;
    t->nobj = 0;
    t->run = t->main_at;
    t->nstack = 0;
    t->next_page = -1;
    t->ntimers = 0;
    t->nanim = 0;
    t->bkcmd = 2;
    t->recmod = 0;
    t->ref_stopped = t->com_stopped = false;
    t->touch_cap = t->pressed = -1;
    t->boot_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    t->eep_loaded = t->eep_dirty = false;
    t->baud = sim_saved_baud(t);
    g_ptr_array_set_size(t->files, 0);           /* the RAM file system does not survive a restart */
    t->tw_file = NULL;
    t->fs_size = ldl_le_p(t->prog + 72);
    t->addr = t->sendxy = t->thsp = t->ussp = t->thup = t->usup = 0;
    t->wup = 255;
    t->asleep = false;
    t->slept_at = 0;
    t->last_touch_ms = t->last_line_ms = t->last_draw_tick = 0;
    t->delay_until = t->delay_after = 0;
    t->dim = t->dims = 100;
    sim_pump(t);
}

static void sim_restart(TjcSim *t)
{
    timer_del(t->wake);
    t->booted = false;
    t->run = -1;
    g_queue_clear_full(&t->lineq, (GDestroyNotify)g_byte_array_unref);
    t->lineq_bytes = 0;
    t->ncur = 0;
    t->overflow = false;
    timer_mod(t->boot_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + SIM_BOOT_NS);
}

static void sim_reset(void *opaque)
{
    TjcX2 *s = opaque;

    for (int i = 0; i < 2; i++) {
        s->uart[i].lq_count = 0;
        s->uart[i].lq_head = 0;
        timer_del(s->uart[i].rx_timer);
    }
    if (s->sim->dl != DL_NONE) {
        sim_dl_end(s->sim);
    }
    sim_restart(s->sim);
}

static void sim_touch(TjcX2 *s, unsigned x, unsigned y, bool down)
{
    TjcSim *t = s->sim;

    if (!t->booted || !t->ok || t->dl != DL_NONE) {
        return;
    }
    sim_touch_event(t, x, y, down);
    sim_pump(t);
}

static void tjc_sim_init(TjcX2 *s)
{
    TjcSim *t = g_new0(TjcSim, 1);

    s->sim = t;
    t->m = s;
    t->prog = s->flash + TJC_FLASH_PROGRAM;
    t->ok = sim_parse(t);
    t->fb = g_new0(uint16_t, SIM_W * SIM_H);
    t->bg = g_new0(uint16_t, SIM_W * SIM_H);
    t->cur = g_malloc(SIM_LINEBUF * 4);
    t->ram = t->ok ? g_malloc0(t->ram_size) : NULL;
    t->aph = 127;
    t->always_redraw = g_strcmp0(scribbler_getenv("TJC_SIM_REDRAW"), "all") == 0;
    t->clip = (SimRect){ 0, 0, SIM_W, SIM_H };
    t->run = -1;
    t->bg_pic = -1;
    t->st_id = -1;
    t->baud = 115200;
    t->dx0 = 0;
    t->dx1 = SIM_W - 1;
    t->dy1 = SIM_H - 1;
    g_queue_init(&t->lineq);
    t->files = g_ptr_array_new_with_free_func(sim_file_free);
    t->tw_buf = g_malloc(4096 + 16);
    for (int i = 0; i < 2; i++) {
        TjcUart *u = &s->uart[i];

        u->m = s;
        u->rx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, uart_rx_due, u);
        qemu_chr_fe_init(&u->chr, serial_hd(i), &error_abort);
        qemu_chr_fe_set_handlers(&u->chr, uart_can_receive, uart_receive, NULL, NULL, u, NULL, true);
    }
    s->con = qemu_graphic_console_create(NULL, 0, &sim_gfx_ops, s);
    qemu_console_resize(s->con, SIM_W, SIM_H);
    tjc_touch_init(s);
    t->wake = timer_new_ns(QEMU_CLOCK_VIRTUAL, sim_wake_timer, t);
    t->boot_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sim_boot, t);
    t->dl_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sim_dl_ready, t);
    qemu_register_reset(sim_reset, s);
    sim_restart(t);
}
