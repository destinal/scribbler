/*
 * TJC X2 panel, simulated: pixels. Included by tjc_x2_sim.c.inc. Written from our own specification of the panel's
 * drawing (see tjc_x2_sim.c.inc); nothing of TJC's is in it.
 *
 * Everything is RGB565. A component is drawn at the opacity `aph` (0..127): fills and glyph runs below 127 blend two
 * horizontally adjacent pixels at a time where they share an aligned word, pictures pixel by pixel with their alpha
 * planes. Erasing a component puts back the page's background under it and redraws every drawn component that
 * touches the erased area, bottom to top, so the result is always the area composed afresh.
 */

static inline uint16_t sim_mix(uint32_t s, uint32_t c, uint32_t a)
{
    uint32_t r = (a * (c >> 11) + (127 - a) * (s >> 11)) >> 7;
    uint32_t g = (a * ((c >> 5) & 63) + (127 - a) * ((s >> 5) & 63)) >> 7;
    uint32_t b = (a * (c & 31) + (127 - a) * (s & 31)) >> 7;

    return r << 11 | g << 5 | b;
}

static SimRect sim_isect(SimRect a, SimRect b)
{
    int x0 = MAX(a.x, b.x), y0 = MAX(a.y, b.y);
    int x1 = MIN(a.x + a.w, b.x + b.w), y1 = MIN(a.y + a.h, b.y + b.h);

    return (SimRect){ x0, y0, MAX(x1 - x0, 0), MAX(y1 - y0, 0) };
}

static bool sim_overlap(SimRect a, SimRect b)
{
    return a.w > 0 && a.h > 0 && b.w > 0 && b.h > 0 && a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h &&
           b.y < a.y + a.h;
}

static SimRect sim_cliprect(TjcSim *t, SimRect r)
{
    return sim_isect(sim_isect(r, t->clip), (SimRect){ 0, 0, SIM_W, SIM_H });
}

/* one row of a fill or a glyph run at opacity a (0 < a < 127): pairs on even x are left alone only if both already
 * have the colour, otherwise both are blended; single pixels at the ends are left alone when they have it */
static void sim_run_blend(uint16_t *row, int x, int n, uint16_t c, uint32_t a)
{
    int end = x + n;

    if (n <= 0) {
        return;
    }
    if (x & 1) {
        if (row[x] != c) {
            row[x] = sim_mix(row[x], c, a);
        }
        x++;
    }
    for (; x + 1 < end; x += 2) {
        if (row[x] == c && row[x + 1] == c) {
            continue;
        }
        row[x] = sim_mix(row[x], c, a);
        row[x + 1] = sim_mix(row[x + 1], c, a);
    }
    if (x < end && row[x] != c) {
        row[x] = sim_mix(row[x], c, a);
    }
}

/* a filled rectangle at the current opacity, inside `clip` (and the clip window, and the screen) */
static void sim_fill(TjcSim *t, SimRect r, uint16_t c)
{
    r = sim_cliprect(t, r);
    if (r.w <= 0 || r.h <= 0 || t->aph <= 0) {
        return;
    }
    for (int y = r.y; y < r.y + r.h; y++) {
        uint16_t *row = t->fb + y * SIM_W;

        if (t->aph >= 127) {
            for (int x = r.x; x < r.x + r.w; x++) {
                row[x] = c;
            }
        } else {
            sim_run_blend(row, r.x, r.w, c, t->aph);
        }
    }
    sim_dirty(t, r.x, r.y, r.w, r.h);
}

/* ---- pictures: a palette part (segments of a palette and run codes) and an optional alpha plane */

static bool sim_pic_decode(TjcSim *t, SimPic *p, uint32_t entry, uint32_t base)
{
    uint32_t w = sp16(t, entry + 12), h = sp16(t, entry + 14), data = base + sp32(t, entry + 8);
    uint32_t size = sp32(t, entry + 16), aoff = sp32(t, entry + 20), npx = w * h, out = 0, bank = 0;
    uint32_t pos, end;

    if (sp8(t, entry + 3) != 4 || !w || !h || w > 4096 || h > 4096 || data + size > t->prog_len ||
        sp32(t, data + 12) != 0x05ddc33c) {
        return false;
    }
    p->w = w;
    p->h = h;
    p->px = g_new0(uint16_t, npx);
    pos = data + 20 + 2;
    end = data + 20 + sp32(t, data + 16);
    while (out < npx && pos < end) {
        uint32_t cnt = sp16(t, pos), iw = sp8(t, pos + 2), pal = pos + 3;

        pos = pal + 2 * cnt;
        while (out < npx && pos < end) {
            uint32_t b = sp8(t, pos++), top, lo, run, idx;

            if (iw == 6) {
                top = b >> 6;
                lo = b & 63;
                if (top == 3) {
                    bank = lo * 64;
                    continue;
                }
            } else {
                top = b >> 5;
                lo = b & 31;
                if (top == 7) {
                    bank = lo * 32;
                    continue;
                }
            }
            if (top == 0) {
                run = sp8(t, pos++);
                if (!run) {
                    break;                       /* the segment's end: a new palette follows */
                }
            } else {
                run = top;
            }
            idx = bank + lo;
            uint16_t c = idx < cnt ? sp16(t, pal + 2 * idx) : 0;
            for (uint32_t k = 0; k < run && out < npx; k++) {
                p->px[out++] = c;
            }
        }
    }
    if (aoff) {
        uint32_t a = data + aoff, aend = data + size;

        p->alpha = g_malloc(npx);
        memset(p->alpha, 127, npx);
        out = 0;
        while (out < npx && a < aend) {
            uint32_t b = sp8(t, a++), n = 1, v;

            if (b & 0x80) {
                v = b & 0x7f;
            } else {
                v = b;
                n = sp8(t, a++);
            }
            for (uint32_t k = 0; k < n && out < npx; k++) {
                p->alpha[out++] = v;
            }
        }
    }
    return true;
}

/* a picture, decoded once and kept while it is used (the least recently used goes first) */
static SimPic *sim_pic_entry(TjcSim *t, uint32_t entry, uint32_t base)
{
    SimPic *victim = &t->pics[0];

    for (int i = 0; i < SIM_PICCACHE; i++) {
        if (t->pics[i].key == entry) {
            t->pics[i].used = ++t->pic_clock;
            return t->pics[i].px ? &t->pics[i] : NULL;
        }
        if (t->pics[i].used < victim->used) {
            victim = &t->pics[i];
        }
    }
    g_free(victim->px);
    g_free(victim->alpha);
    memset(victim, 0, sizeof(*victim));
    victim->key = entry;
    victim->used = ++t->pic_clock;
    if (!sim_pic_decode(t, victim, entry, base)) {
        g_free(victim->px);
        g_free(victim->alpha);
        victim->px = NULL;
        victim->alpha = NULL;
        return NULL;
    }
    return victim;
}

static SimPic *sim_pic(TjcSim *t, uint32_t n)
{
    if (n >= t->npics) {
        return NULL;
    }
    return sim_pic_entry(t, t->pics_at + 24 * n, t->pics_at);
}

/* the region (sx, sy, w, h) of a picture drawn at (dx, dy), inside `clip`, at the current opacity */
static void sim_pic_draw(TjcSim *t, SimPic *p, int dx, int dy, int sx, int sy, int w, int h, SimRect clip)
{
    SimRect c;

    if (!p || t->aph <= 0) {
        return;
    }
    if (sx < 0) {                                /* a negative source offset moves the destination */
        dx -= sx;
        w += sx;
        sx = 0;
    }
    if (sy < 0) {
        dy -= sy;
        h += sy;
        sy = 0;
    }
    w = MIN(w, p->w - sx);
    h = MIN(h, p->h - sy);
    c = sim_cliprect(t, sim_isect(clip, (SimRect){ dx, dy, w, h }));
    if (c.w <= 0 || c.h <= 0) {
        return;
    }
    sx += c.x - dx;
    sy += c.y - dy;
    for (int y = 0; y < c.h; y++) {
        uint16_t *row = t->fb + (c.y + y) * SIM_W + c.x;
        const uint16_t *src = p->px + (sy + y) * p->w + sx;
        const uint8_t *al = p->alpha ? p->alpha + (sy + y) * p->w + sx : NULL;

        if (!al && t->aph >= 127) {
            memcpy(row, src, c.w * 2);
            continue;
        }
        for (int x = 0; x < c.w; x++) {
            uint32_t e = (t->aph * (al ? al[x] : 127)) >> 7;

            if (e >= 126) {
                row[x] = src[x];
            } else if (e) {
                row[x] = sim_mix(row[x], src[x], e);
            }
        }
    }
    sim_dirty(t, c.x, c.y, c.w, c.h);
}

/* ---- fonts and text */

typedef struct SimGlyph {
    int w, l, r;
    uint32_t data, size;
} SimGlyph;

static uint32_t sim_glyph_entry(TjcSim *t, SimFont *f, uint32_t code)
{
    if (f->kind == 1) {
        return code < f->count ? code : 0;
    }
    if (f->kind == 2) {
        int lo = 0, hi = (int)f->count - 1;

        while (lo < hi) {
            int mid = lo + (hi - lo) / 2;
            uint32_t c = sp16(t, f->index + 10 * mid);

            if (code < c) {
                hi = mid - 1;
            } else if (code > c) {
                lo = mid + 1;
            } else {
                return mid;
            }
        }
        return lo >= 0 && sp16(t, f->index + 10 * lo) == code ? lo : 0;
    }
    return code >= 32 ? code - 32 : 0;
}

static SimGlyph sim_glyph(TjcSim *t, SimFont *f, uint32_t code)
{
    uint32_t e = f->index + 10 * sim_glyph_entry(t, f, code);
    uint32_t off = sp8(t, e + 5) | sp8(t, e + 6) << 8 | sp8(t, e + 7) << 16;

    return (SimGlyph){ sp8(t, e + 2), sp8(t, e + 3), sp8(t, e + 4), f->index + (f->units8 ? off * 8 : off),
                       sp16(t, e + 8) };
}

/* the next character of a text: its code, or -1 at the end; *i moves on */
static int sim_next_char(const uint8_t *s, int len, int *i, bool utf8)
{
    while (*i < len) {
        uint32_t b = s[*i], code;
        int n;

        if (!b || (b == 0xff && *i + 1 < len && s[*i + 1] == 0xff)) {
            return -1;
        }
        (*i)++;
        if (!utf8 || b < 0x80) {
            return b;
        }
        if ((b & 0xe0) == 0xc0) {
            n = 1;
            code = b & 0x1f;
        } else if ((b & 0xf0) == 0xe0) {
            n = 2;
            code = b & 0x0f;
        } else if ((b & 0xf8) == 0xf0) {
            n = 3;
            code = b & 0x07;
        } else {
            continue;                            /* a stray byte: skipped */
        }
        for (int k = 0; k < n && *i < len && s[*i]; k++) {
            uint32_t c = s[(*i)++];

            if ((c & 0xc0) == 0x80) {
                code = code << 6 | (c & 0x3f);
            }
        }
        return code & 0xffff;
    }
    return -1;
}

/* one glyph pixel run (k pixels from bitmap position p, all at level lv; 7 = solid) */
static void sim_glyph_run(TjcSim *t, int gx, int gy, int gw, int p, int k, int lv, uint16_t c, SimRect clip)
{
    uint32_t a = lv == 7 ? t->aph : (lv * t->aph) >> 3;

    if (!a) {
        return;
    }
    while (k > 0) {
        int row = p / gw, col = p % gw, n = MIN(k, gw - col);
        int y = gy + row, x0 = MAX(gx + col, clip.x), x1 = MIN(gx + col + n, clip.x + clip.w);

        if (y >= clip.y && y < clip.y + clip.h && x0 < x1) {
            uint16_t *line = t->fb + y * SIM_W;

            if (a >= 127) {
                for (int x = x0; x < x1; x++) {
                    line[x] = c;
                }
            } else if (lv == 7) {
                sim_run_blend(line, x0, x1 - x0, c, a);
            } else {
                for (int x = x0; x < x1; x++) {
                    if (line[x] != c) {
                        line[x] = sim_mix(line[x], c, a);
                    }
                }
            }
        }
        p += n;
        k -= n;
    }
}

static void sim_glyph_draw(TjcSim *t, SimFont *f, SimGlyph *g, int x, int y, uint16_t c, SimRect clip)
{
    int gw = g->l + g->w + g->r, total, p = 0, gx = x - g->l;
    uint32_t pos = g->data, end = g->data + g->size, fmt;

    if (g->size < 2 || gw <= 0) {
        return;
    }
    total = gw * f->height;
    fmt = sp8(t, pos++);
    while (pos < end && p < total) {
        uint32_t b = sp8(t, pos++);

        if (fmt == 3) {
            if ((b & 0xc0) == 0xc0) {
                sim_glyph_run(t, gx, y, gw, p, 1, (b >> 3) & 7, c, clip);
                sim_glyph_run(t, gx, y, gw, p + 1, 1, b & 7, c, clip);
                p += 2;
            } else if ((b & 0xc0) == 0x80) {
                p += (b >> 3) & 7;
                sim_glyph_run(t, gx, y, gw, p, 1, b & 7, c, clip);
                p += 1;
            } else if ((b & 0xe0) == 0x60) {
                p += b & 31;
                sim_glyph_run(t, gx, y, gw, p, 2, 7, c, clip);
                p += 2;
            } else if ((b & 0xe0) == 0x40) {
                p += b & 31;
                sim_glyph_run(t, gx, y, gw, p, 1, 7, c, clip);
                p += 1;
            } else if ((b & 0xe0) == 0x20) {
                sim_glyph_run(t, gx, y, gw, p, b & 31, 7, c, clip);
                p += b & 31;
            } else {
                p += b & 31;
            }
        } else {
            int skip = 0, solid = 0;

            if ((b & 0xc0) == 0xc0) {
                skip = (b >> 3) & 7;
                solid = b & 7;
            } else if ((b & 0xe0) == 0xa0) {
                skip = b & 31;
                solid = 4;
            } else if ((b & 0xe0) == 0x80) {
                skip = b & 31;
                solid = 3;
            } else if ((b & 0xe0) == 0x60) {
                skip = b & 31;
                solid = 2;
            } else if ((b & 0xe0) == 0x40) {
                skip = b & 31;
                solid = 1;
            } else if ((b & 0xe0) == 0x20) {
                solid = b & 31;
            } else {
                skip = b & 31;
            }
            p += skip;
            sim_glyph_run(t, gx, y, gw, p, solid, 7, c, clip);
            p += solid;
        }
    }
    sim_dirty(t, gx, y, gw, f->height);
}

typedef struct SimText {
    SimRect box;
    int font, xcen, ycen, sta, spax, spay, inset;
    uint32_t pco, bco;                  /* bco: a colour (sta 1) or a picture (sta 0, 2) */
    bool isbr, pw, nostop;
    int yshift;                         /* sliding text: the text moves up by this much */
    int32_t *yclamp;                    /* sliding text: its val_y, held within its limits before it is drawn */
    const uint8_t *txt;
    int len;
    int *height;                        /* if set: the laid-out height (whole text) */
} SimText;

/* lay out (and if `draw`, draw) a text from (tx, ty) in a box ending at (ex, ey); returns the width; *lines */
static int sim_text_lay(TjcSim *t, SimText *a, SimFont *f, int x, int tx, int ty, int ex, int ey, bool draw,
                        int *lines, SimRect clip)
{
    int i = 0, px = tx, py = ty, width = 0, nl = 1, used = 1;

    while (i < a->len) {
        int code;

        if (a->txt[i] == '\r' && i + 1 < a->len && a->txt[i + 1] == '\n') {
            i += 2;
            nl++;
            px = tx;
            py += f->height + a->spay;
            if (draw && !a->nostop && py > ey) {
                break;
            }
            continue;
        }
        code = sim_next_char(a->txt, a->len, &i, f->utf8);
        if (code < 0) {
            break;
        }
        if (a->pw && code != '|' && code != ' ') {
            code = '*';
        }
        SimGlyph g = sim_glyph(t, f, code);
        if (a->isbr && px + g.w - 1 > ex) {
            nl++;
            px = tx;
            py += f->height + a->spay;
            if (draw && !a->nostop && py > ey) {
                break;
            }
        }
        width = MAX(width, px + g.w - x);
        used = nl;
        if (draw && px <= ex && py <= ey) {
            sim_glyph_draw(t, f, &g, px, py, a->pco, clip);
        }
        px += g.w + a->spax;
    }
    *lines = used;                               /* line breaks after the last character start no line (seen on the panel) */
    return width;
}

/* a run of text in a box: background, then the text laid out and aligned; returns an error code or -1 */
static int sim_text(TjcSim *t, SimText *a)
{
    SimRect b = a->box;
    int ex, ey, sta = a->sta >= 10 ? a->sta - 10 : a->sta, lines, w, hgt, tx, ty, d;
    SimFont *f;
    SimRect clip;

    if (a->inset > 0 && b.w > 2 * a->inset && b.h > 2 * a->inset) {
        b = (SimRect){ b.x + a->inset, b.y + a->inset, b.w - 2 * a->inset, b.h - 2 * a->inset };
    }
    ex = MIN(b.x + b.w - 1, SIM_W - 1);
    ey = MIN(b.y + b.h - 1, SIM_H - 1);
    clip = sim_cliprect(t, (SimRect){ b.x, b.y, ex - b.x + 1, ey - b.y + 1 });
    if (sta == 1) {
        sim_fill(t, clip, a->bco);
    } else if (sta == 0 || sta == 2) {
        SimPic *p = a->bco < t->npics ? sim_pic(t, a->bco) : NULL;

        if (!p) {
            return 0x04;
        }
        if (sta == 0) {
            sim_pic_draw(t, p, b.x, b.y, b.x, b.y, ex - b.x + 1, ey - b.y + 1, clip);
        } else {
            sim_pic_draw(t, p, b.x, b.y, 0, 0, ex - b.x + 1, ey - b.y + 1, clip);
        }
    }
    if (!a->txt || !a->len || !a->txt[0]) {
        if (a->height) {
            *a->height = 0;
        }
        if (a->yclamp && a->font >= 0 && a->font < t->nfonts && t->fonts[a->font].ok) {
            *a->yclamp = 0;                      /* no text: no offset */
        }
        return -1;
    }
    if (a->font < 0 || a->font >= t->nfonts || !t->fonts[a->font].ok) {
        return 0x05;
    }
    f = &t->fonts[a->font];
    w = sim_text_lay(t, a, f, b.x, b.x, b.y, ex, ey, false, &lines, clip);
    hgt = lines * (f->height + a->spay) - a->spay;
    if (a->height) {
        *a->height = hgt;
    }
    if (a->yclamp) {
        /* a sliding text's offset, as drawing it leaves it (SPEC 7.6): at most 32 pixels past either end */
        int32_t v = *a->yclamp, maxy = MAX(hgt - (ey - b.y + 1), 0);

        v = MAX(v, -32);
        v = MIN(v, hgt - f->height);
        v = MIN(v, maxy + 32);
        *a->yclamp = v;
        a->yshift = v;
    }
    tx = b.x;
    ty = b.y;
    d = (ex - b.x + 1) - w;
    if (a->xcen && d > 1) {
        tx += a->xcen == 1 ? d / 2 : d;
    }
    d = (ey - b.y + 1) - hgt;
    if (a->ycen && d > 1) {
        ty += a->ycen == 1 ? d / 2 : d;
    }
    sim_text_lay(t, a, f, b.x, tx, ty - a->yshift, ex, ey, true, &lines, clip);
    return -1;
}

/* ---- component types */

static const uint8_t *sim_str_at(TjcSim *t, uint32_t ptr, int *len)
{
    const uint8_t *s = sr_str(t, ptr);

    *len = 0;
    if (s) {
        uint32_t room = t->ram_size - ptr;

        *len = strnlen((const char *)s, room);
    }
    return s;
}

/* border width and colours of a box (style 1: borderw in borderc; 2 sunken, 3 raised: 1 pixel; button style 4: raised,
 * sunken while pressed) */
static int sim_border(int sta, int style, int borderw, bool pressed, uint16_t borderc, uint16_t *c1, uint16_t *c2)
{
    if (style == 4) {
        style = pressed ? 2 : 3;
    }
    switch (style) {
    case 1:
        *c1 = *c2 = borderc;
        return borderw;
    case 2:
        *c1 = 0x4228;
        *c2 = 0xe71c;
        return 1;
    case 3:
        *c1 = 0xe71c;
        *c2 = 0x4228;
        return 1;
    }
    return 0;
}

static void sim_border_draw(TjcSim *t, SimRect r, int b, uint16_t c1, uint16_t c2)
{
    if (b <= 0) {
        return;
    }
    sim_fill(t, (SimRect){ r.x, r.y, r.w, b }, c1);
    sim_fill(t, (SimRect){ r.x, r.y + r.h - b, r.w, b }, c2);
    sim_fill(t, (SimRect){ r.x, r.y, b, r.h }, c1);
    sim_fill(t, (SimRect){ r.x + r.w - b, r.y, b, r.h }, c2);
}

/* a number as the number component shows it */
static int sim_format_number(int32_t v, int lenth, int format, char *out)
{
    char digits[48];
    int n = 0, neg = 0;

    if (format == 2) {
        uint32_t u = v;
        int nd = u <= 0xff ? 2 : u <= 0xffff ? 4 : u <= 0xffffff ? 6 : 8;

        lenth = MIN(lenth, 8);
        snprintf(digits, sizeof(digits), "%08X", u);
        if (lenth && lenth > nd) {
            nd = lenth;
        }
        memmove(digits, digits + 8 - nd, nd + 1);
        if (lenth && nd > lenth) {
            digits[lenth] = 0;
        }
        strcpy(out, digits);
        return strlen(out);
    }
    lenth = MIN(lenth, 15);
    uint32_t u = v < 0 ? (uint32_t)-(int64_t)v : (uint32_t)v;
    neg = v < 0;
    char tmp[16];
    int k = snprintf(tmp, sizeof(tmp), "%u", u);
    for (int i = 0; i < k; i++) {
        if (format == 1 && i && (k - i) % 3 == 0) {
            digits[n++] = ',';
        }
        digits[n++] = tmp[i];
    }
    digits[n] = 0;
    n = 0;
    if (neg) {
        out[n++] = '-';
    }
    int dl = strlen(digits);
    if (lenth && dl < lenth) {
        for (int i = dl; i < lenth; i++) {
            out[n++] = '0';
        }
        memcpy(out + n, digits, dl + 1);
    } else if (lenth && dl > lenth) {
        memcpy(out + n, digits, lenth);
        out[n + lenth] = 0;
    } else {
        memcpy(out + n, digits, dl + 1);
    }
    return strlen(out);
}

/* button, text, number, sliding text: background by sta, text, border */
static int sim_draw_textual(TjcSim *t, int id, int ty_, SimRect r)
{
    uint32_t b = t->mem[id];
    int sta = sr8(t, b + 56), style = sr8(t, b + 57), bw = sr8(t, b + 60);
    uint16_t bc = sr16(t, b + 58), c1 = 0, c2 = 0;
    bool pressed = ty_ == TY_BUTTON && sr8(t, b + 72) == 1;
    SimText a = { .box = r, .font = sr8(t, b + 61), .sta = sta == 3 ? 3 : sta, .bco = sr16(t, b + 62) };
    char num[48];
    int err, border;

    if (sta == 3) {
        a.sta = 3;
    }
    switch (ty_) {
    case TY_BUTTON:
        if (pressed) {
            a.bco = sr16(t, b + 64);
        }
        a.pco = sr16(t, b + (pressed ? 68 : 66));
        a.xcen = sr8(t, b + 70);
        a.ycen = sr8(t, b + 71);
        a.txt = sim_str_at(t, sr32(t, b + 76), &a.len);
        a.isbr = sr8(t, b + 80);
        a.spax = sr8(t, b + 81);
        a.spay = sr8(t, b + 82);
        break;
    case TY_NUMBER:
        a.pco = sr16(t, b + 64);
        a.xcen = sr8(t, b + 66);
        a.ycen = sr8(t, b + 67);
        a.len = sim_format_number(sr32(t, b + 68), sr8(t, b + 72), sr8(t, b + 73), num);
        a.txt = (const uint8_t *)num;
        a.isbr = sr8(t, b + 76);
        a.spax = sr8(t, b + 77);
        a.spay = sr8(t, b + 78);
        break;
    default:                                     /* text, sliding text */
        a.pco = sr16(t, b + 64);
        a.xcen = sr8(t, b + 66);
        a.ycen = ty_ == TY_TEXT ? sr8(t, b + 67) : 0;
        a.pw = ty_ == TY_TEXT && sr8(t, b + 68);
        a.txt = sim_str_at(t, sr32(t, b + 72), &a.len);
        a.isbr = sr8(t, b + 76);
        a.spax = sr8(t, b + 77);
        a.spay = sr8(t, b + 78);
        break;
    }
    border = sim_border(sta, style, bw, pressed, bc, &c1, &c2);
    if (ty_ == TY_NUMBER ? (style == 1 && sta != 1) : sta != 1) {
        border = 0;
    }
    a.inset = border;
    if (ty_ == TY_SLTEXT) {
        int hgt = 0;
        int32_t vy = (int32_t)sr32(t, b + 96);

        a.nostop = true;
        a.yshift = vy;
        a.yclamp = &vy;
        a.height = &hgt;
        a.isbr = true;
        err = sim_text(t, &a);
        sw32(t, b + 96, vy);
        sim_border_draw(t, r, border, c1, c2);
        /* the scroll bar */
        SimRect box = r;
        if (border && r.w > 2 * border && r.h > 2 * border) {
            box = (SimRect){ r.x + border, r.y + border, r.w - 2 * border, r.h - 2 * border };
        }
        int maxy = MAX(hgt - box.h, 0), left = sr8(t, b + 68);
        sw32(t, b + 92, maxy);
        if (maxy > 0 && (left == 2 || (left == 1 && sr8(t, b + 67))) && box.h - 20 > 20) {
            int save = t->aph;

            t->aph = t->aph * 60 / 128;
            int top = MAX(0, MIN(vy * (box.h - 20) / maxy, box.h - 20));   /* inside the box, also past an end */

            sim_fill(t, (SimRect){ box.x + box.w - 1 - 3, box.y + top, 4, 20 }, 0x528a);
            t->aph = save;
        }
        return err;
    }
    err = sim_text(t, &a);
    sim_border_draw(t, r, border, c1, c2);
    return err;
}

/* a filled circle (radius r, centre cx, cy), its edge covered by 4 x 4 samples a pixel */
static void sim_circle(TjcSim *t, int cx, int cy, int r, uint16_t c, bool outline)
{
    int save = t->aph;

    for (int y = cy - r - 1; y <= cy + r + 1; y++) {
        for (int x = cx - r - 1; x <= cx + r + 1; x++) {
            int in = 0;

            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    double fx = x + (sx + 0.5) / 4 - (cx + 0.5), fy = y + (sy + 0.5) / 4 - (cy + 0.5);
                    double d2 = fx * fx + fy * fy;

                    if (outline ? (d2 <= (r + 0.5) * (r + 0.5) && d2 >= (r - 0.5) * (r - 0.5))
                                : d2 <= (r + 0.5) * (r + 0.5)) {
                        in++;
                    }
                }
            }
            if (in) {
                t->aph = save * in / 16;
                sim_fill(t, (SimRect){ x, y, 1, 1 }, c);
            }
        }
    }
    t->aph = save;
}

/* a rounded rectangle (radius rad) */
static void sim_rounded(TjcSim *t, SimRect r, int rad, uint16_t c)
{
    if (rad < 2) {
        sim_fill(t, r, c);
        return;
    }
    sim_fill(t, (SimRect){ r.x + rad, r.y, r.w - 2 * rad, r.h }, c);
    sim_fill(t, (SimRect){ r.x, r.y + rad, rad, r.h - 2 * rad }, c);
    sim_fill(t, (SimRect){ r.x + r.w - rad, r.y + rad, rad, r.h - 2 * rad }, c);
    int save = t->aph;
    for (int q = 0; q < 4; q++) {
        int ox = q & 1 ? r.x + r.w - rad : r.x, oy = q & 2 ? r.y + r.h - rad : r.y;
        double ccx = q & 1 ? r.x + r.w - rad : r.x + rad, ccy = q & 2 ? r.y + r.h - rad : r.y + rad;

        for (int y = oy; y < oy + rad; y++) {
            for (int x = ox; x < ox + rad; x++) {
                int in = 0;

                for (int s = 0; s < 16; s++) {
                    double fx = x + ((s & 3) + 0.5) / 4 - ccx, fy = y + ((s >> 2) + 0.5) / 4 - ccy;

                    in += fx * fx + fy * fy <= (double)rad * rad;
                }
                if (in) {
                    t->aph = save * in / 16;
                    sim_fill(t, (SimRect){ x, y, 1, 1 }, c);
                }
            }
        }
    }
    t->aph = save;
}

static void sim_draw_progress(TjcSim *t, int id, SimRect r)
{
    uint32_t b = t->mem[id];
    int sta = sr8(t, b + 56), dez = sr8(t, b + 57), v = MIN(sr8(t, b + 58), 100), dis = sr8(t, b + 59);
    uint16_t bco = sr16(t, b + 60), pco = sr16(t, b + 62);
    int len = dez ? r.h : r.w, L = v * len / 100, R = MIN(r.w, r.h) / 2;

    if (dis < 100) {
        R = R * dis / 100;
    }
    if (sta == 1) {
        if (!dez) {
            sim_pic_draw(t, sim_pic(t, bco), r.x + L, r.y, L, 0, r.w - L, r.h, r);
            sim_pic_draw(t, sim_pic(t, pco), r.x, r.y, 0, 0, L, r.h, r);
        } else {
            sim_pic_draw(t, sim_pic(t, bco), r.x, r.y, 0, 0, r.w, r.h - L, r);
            sim_pic_draw(t, sim_pic(t, pco), r.x, r.y + r.h - L, 0, r.h - L, r.w, L, r);
        }
        return;
    }
    if (!R) {
        if (!dez) {
            sim_fill(t, (SimRect){ r.x + L, r.y, r.w - L, r.h }, bco);
            sim_fill(t, (SimRect){ r.x, r.y, L, r.h }, pco);
        } else {
            sim_fill(t, (SimRect){ r.x, r.y, r.w, r.h - L }, bco);
            sim_fill(t, (SimRect){ r.x, r.y + r.h - L, r.w, L }, pco);
        }
        return;
    }
    int shorter = MIN(r.w, r.h), rad = MIN(R, shorter / 2 - (shorter % 2 == 0 ? 1 : 0)), ov = MIN(2 * R, L);
    if (len < 2 * R) {
        return;
    }
    if (!dez) {
        sim_rounded(t, (SimRect){ r.x + L - ov, r.y, r.w - L + ov, r.h }, rad, bco);
        if (L > 0) {
            sim_rounded(t, (SimRect){ r.x, r.y, MAX(L, 2 * R), r.h }, rad, pco);
        }
    } else {
        sim_rounded(t, (SimRect){ r.x, r.y, r.w, r.h - L + ov }, rad, bco);
        if (L > 0) {
            int hh = MAX(L, 2 * R);
            sim_rounded(t, (SimRect){ r.x, r.y + r.h - hh, r.w, hh }, rad, pco);
        }
    }
}

/* a slider's thumb size (*tw, *th), its length and the thumb's length along it, and the thumb's position for `val` */
static int sim_slider_geom(TjcSim *t, int id, SimRect r, int val, int *tw, int *th, int *len, int *tl)
{
    uint32_t b = t->mem[id];
    int mode = sr8(t, b + 56), psta = sr8(t, b + 58);
    int wid = sr8(t, b + 59), hig = sr8(t, b + 60);
    int maxv = sr16(t, b + 68), minv = sr16(t, b + 70), p;

    if (psta == 1) {
        SimPic *thumb = sim_pic(t, sr16(t, b + 64));

        *tw = thumb ? thumb->w : 0;
        *th = thumb ? thumb->h : 0;
    } else {
        int sh = MIN(MIN(r.w, r.h), 255);

        *tw = wid != 255 ? wid : sh;
        *th = hig != 255 ? hig : sh;
    }
    *tw = MIN(*tw, r.w);
    *th = MIN(*th, r.h);
    if (psta == 0) {
        *tw -= *tw > 0 && !(*tw & 1);
        *th -= *th > 0 && !(*th & 1);
    }
    if (!*tw || !*th) {
        *tw = *th = 0;
    }
    *len = mode ? r.h : r.w;
    *tl = mode ? *th : *tw;
    p = maxv > minv ? (val - minv) * (*len - *tl) / (maxv - minv) : 0;
    return MAX(0, MIN(p, *len - *tl));
}

static void sim_draw_slider(TjcSim *t, int id, SimRect r)
{
    uint32_t b = t->mem[id];
    int mode = sr8(t, b + 56), sta = sr8(t, b + 57), psta = sr8(t, b + 58);
    uint16_t back = sr16(t, b + 62), pco = sr16(t, b + 64), fillp = sr16(t, b + 78);
    int tw, th, len, tl, p, k;
    SimPic *thumb = psta == 1 ? sim_pic(t, pco) : NULL;

    p = sim_slider_geom(t, id, r, sr16(t, b + 66), &tw, &th, &len, &tl);
    k = p + (mode ? th : tw) / 2;
    if (sta == 0) {
        SimPic *tp = sim_pic(t, back), *fp = sim_pic(t, fillp);

        sim_pic_draw(t, tp, r.x, r.y, r.x, r.y, r.w, r.h, r);
        if (mode) {
            sim_pic_draw(t, fp, r.x, r.y + r.h - k, r.x, r.y + r.h - k, r.w, k, r);
        } else {
            sim_pic_draw(t, fp, r.x, r.y, r.x, r.y, k, r.h, r);
        }
    } else if (sta == 1) {
        sim_fill(t, r, back);
        if (mode) {
            sim_fill(t, (SimRect){ r.x, r.y + r.h - k, r.w, k }, fillp);
        } else {
            sim_fill(t, (SimRect){ r.x, r.y, k, r.h }, fillp);
        }
    } else {
        sim_pic_draw(t, sim_pic(t, back), r.x, r.y, 0, 0, r.w, r.h, r);
        sim_pic_draw(t, sim_pic(t, fillp), r.x, r.y, 0, 0, mode ? r.w : k, r.h, r);
    }
    if (tw > 3 && th > 3) {
        int x = mode ? r.x + (r.w - tw) / 2 : r.x + p, y = mode ? r.y + r.h - p - th : r.y + (r.h - th) / 2;

        if (psta == 1) {
            sim_pic_draw(t, thumb, x, y, 0, 0, tw, th, r);
        } else if (psta == 2) {
            sim_fill(t, (SimRect){ x, y, tw, th }, pco);
        } else {
            sim_circle(t, x + tw / 2, y + th / 2, MIN(tw, th) / 2, pco, false);
        }
    }
}

/* an animation's frame `fr` of resource `vid`: its picture entry, or 0 */
static uint32_t sim_anim_frame(TjcSim *t, int vid, int fr, uint32_t *base, int *nframes)
{
    uint32_t h = t->anims_at + 76 * vid, list, n;

    if (vid < 0 || vid >= t->nanims || sp32(t, h) != 0x564f4d47) {   /* "GMOV" */
        return 0;
    }
    list = t->anims_at + sp32(t, h + 8);
    n = sp32(t, h + 12);
    *nframes = n;
    *base = list;
    if (!n) {
        return 0;
    }
    return list + 40 * (fr % n);
}

static SimAnim *sim_anim_of(TjcSim *t, int id)
{
    for (int i = 0; i < t->nanim; i++) {
        if (t->anims[i].id == id) {
            return &t->anims[i];
        }
    }
    return NULL;
}

static void sim_draw_gmov(TjcSim *t, int id, SimRect r)
{
    uint32_t b = t->mem[id], base, e;
    SimAnim *an = sim_anim_of(t, id);
    int n = 0;

    e = sim_anim_frame(t, sr16(t, b + 56), 0, &base, &n);
    if (e && an && an->frame > 0) {
        e = sim_anim_frame(t, sr16(t, b + 56), MIN(an->frame, n - 1), &base, &n);
    }
    if (e) {
        sim_pic_draw(t, sim_pic_entry(t, e, base), r.x, r.y, 0, 0, r.w, r.h, r);
    }
}

/* "Show Picture Error!", drawn where a picture's data was found but could not be decoded: 8 x 16 character cells,
 * opaque, red on blue, from the picture's corner; a line ends once the pen reaches the right edge, and the next one
 * starts at x modulo 256 (as the panel does); drawing stops when a line would start at or below the bottom edge.
 * The panel's own built-in font is not copied: these cells are our own, drawn to its metrics (capitals and ascenders
 * on rows 3-13, x-height rows 7-13), for the characters this text uses. Compared with a tolerance in the tests. */
static const struct {
    char ch;
    uint8_t rows[11];                   /* rows 3 to 13 of the cell; bit 7 is the leftmost column */
} sim_err_font[] = {
    { 'S', { 0x3c, 0x66, 0x60, 0x60, 0x30, 0x18, 0x0c, 0x06, 0x06, 0x66, 0x3c } },
    { 'P', { 0x7c, 0x66, 0x66, 0x66, 0x7c, 0x60, 0x60, 0x60, 0x60, 0x60, 0x60 } },
    { 'E', { 0x7e, 0x60, 0x60, 0x60, 0x7c, 0x60, 0x60, 0x60, 0x60, 0x60, 0x7e } },
    { '!', { 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00, 0x18, 0x18 } },
    { 'h', { 0x60, 0x60, 0x60, 0x60, 0x7c, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66 } },
    { 'i', { 0x00, 0x18, 0x00, 0x00, 0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3c } },
    { 't', { 0x00, 0x00, 0x30, 0x30, 0x7c, 0x30, 0x30, 0x30, 0x30, 0x30, 0x1c } },
    { 'o', { 0, 0, 0, 0, 0x3c, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3c } },
    { 'w', { 0, 0, 0, 0, 0x63, 0x63, 0x63, 0x6b, 0x6b, 0x7f, 0x36 } },
    { 'c', { 0, 0, 0, 0, 0x3c, 0x66, 0x60, 0x60, 0x60, 0x66, 0x3c } },
    { 'u', { 0, 0, 0, 0, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3e } },
    { 'r', { 0, 0, 0, 0, 0x6c, 0x76, 0x60, 0x60, 0x60, 0x60, 0x60 } },
    { 'e', { 0, 0, 0, 0, 0x3c, 0x66, 0x66, 0x7e, 0x60, 0x66, 0x3c } },
};

static void sim_picture_error(TjcSim *t, SimRect r)
{
    static const char text[] = "Show Picture Error!";
    int x = MAX(r.x, 0), y = MAX(r.y, 0), px = x, py = y;
    SimRect scr = sim_cliprect(t, (SimRect){ 0, 0, SIM_W, SIM_H });

    for (const char *c = text; *c; c++) {
        if (px >= x + r.w) {
            px = x % 256;
            py += 16;
        }
        if (py >= y + r.h) {
            break;
        }
        const uint8_t *rows = NULL;
        for (int k = 0; k < ARRAY_SIZE(sim_err_font); k++) {
            if (sim_err_font[k].ch == *c) {
                rows = sim_err_font[k].rows;
            }
        }
        for (int yy = 0; yy < 16; yy++) {
            for (int xx = 0; xx < 8; xx++) {
                int sx = px + xx, sy = py + yy;
                bool ink = rows && yy >= 3 && yy <= 13 && (rows[yy - 3] >> (7 - xx)) & 1;

                if (sx >= scr.x && sx < scr.x + scr.w && sy >= scr.y && sy < scr.y + scr.h) {
                    t->fb[sy * SIM_W + sx] = ink ? 0xf800 : 0x001f;
                }
            }
        }
        sim_dirty(t, px, py, 8, 16);
        px += 8;
    }
}

/* ColPic: a picture carried as text (each 4 characters 3 bytes, 6 bits a character: the code - 0x30, '~' standing
 * for 44), which is a version-3 palette picture: a 32-byte header (version 3, width at 4, height at 8, the marker at
 * 12, the palette's size at 16, the codes' size at 20), the palette at 32, then run codes as the pictures' with 5-bit
 * indices and no segments. Drawn at (x, y) inside the rectangle; pixels it does not cover are black. A buffer whose
 * header is not valid (an empty one too) fills the rectangle with black. */
static void sim_draw_colpic(TjcSim *t, int id, SimRect r)
{
    uint32_t b = t->mem[id], size = sr32(t, b + 64), buf = sr32(t, b + 68), len, nb, w, h, pal, psize, csize;
    const uint8_t *txt = buf < t->ram_size ? t->ram + buf : NULL;
    uint8_t *data;

    len = txt ? strnlen((const char *)txt, MIN(size, t->ram_size - buf)) : 0;
    if (len < 45) {
        sim_fill(t, r, 0);
        return;
    }
    nb = len / 4 * 3;
    data = g_malloc(nb);
    for (uint32_t i = 0; i + 4 <= len; i += 4) {
        uint32_t v = 0;

        for (int k = 0; k < 4; k++) {
            uint8_t ch = txt[i + k];

            v = v << 6 | ((ch == '~' ? 44 : ch - 0x30) & 63);
        }
        data[i / 4 * 3] = v >> 16;
        data[i / 4 * 3 + 1] = v >> 8;
        data[i / 4 * 3 + 2] = v;
    }
    w = ldl_le_p(data + 4);
    h = ldl_le_p(data + 8);
    psize = ldl_le_p(data + 16);
    csize = ldl_le_p(data + 20);
    pal = 32;
    if (data[0] != 3 || ldl_le_p(data + 12) != 0x05ddc33c || !w || !h || w > 2048 || h > 2048) {
        sim_fill(t, r, 0);
        g_free(data);
        return;
    }
    SimPic p = { .w = w, .h = h, .px = g_new0(uint16_t, w * h) };
    uint32_t pos = pal + psize, end = MIN(nb, pos + csize), out = 0, bank = 0, ncol = psize / 2;
    while (pos < end && out < w * h) {
        uint32_t c = data[pos++], top = c >> 5, lo = c & 31, run;

        if (top == 7) {
            bank = lo * 32;
            continue;
        }
        if (top == 0) {
            run = pos < end ? data[pos++] : 0;
        } else {
            run = top;
        }
        uint32_t idx = bank + lo;
        uint16_t col = idx < ncol && pal + 2 * idx + 2 <= nb ? lduw_le_p(data + pal + 2 * idx) : 0;
        for (uint32_t k = 0; k < run && out < w * h; k++) {
            p.px[out++] = col;
        }
    }
    sim_pic_draw(t, &p, r.x, r.y, 0, 0, r.w, r.h, r);
    g_free(p.px);
    g_free(data);
}

/* draw one component (its opacity already set); an error code for the reply, or -1 */
static int sim_draw_one(TjcSim *t, int id)
{
    int ty_ = sim_type(t, id);
    SimRect r = sim_rect(t, id);
    uint32_t b = t->mem[id];

    switch (ty_) {
    case TY_BUTTON:
    case TY_TEXT:
    case TY_NUMBER:
    case TY_SLTEXT:
        return sim_draw_textual(t, id, ty_, r);
    case TY_PICTURE:
        sim_pic_draw(t, sim_pic(t, sr16(t, b + 56)), r.x, r.y, 0, 0, r.w, r.h, r);
        return -1;
    case TY_CROP:
        sim_pic_draw(t, sim_pic(t, sr16(t, b + 56)), r.x, r.y, r.x, r.y, r.w, r.h, r);
        return -1;
    case TY_PROGRESS:
        sim_draw_progress(t, id, r);
        return -1;
    case TY_RADIO: {
        int rad = r.w / 2 - (r.w % 2 == 0 ? 1 : 0);

        sim_circle(t, r.x + rad, r.y + rad, rad, sr16(t, b + 56), false);
        sim_circle(t, r.x + rad, r.y + rad, rad, 0x4228, true);
        if (sr8(t, b + 60) == 1) {
            sim_circle(t, r.x + rad, r.y + rad, rad / 2, sr16(t, b + 58), false);
        }
        return -1;
    }
    case TY_SLIDER:
        sim_draw_slider(t, id, r);
        return -1;
    case TY_GMOV:
        sim_draw_gmov(t, id, r);
        return -1;
    case TY_EXPIC: {
        /* the file named by `path`, from the RAM file system: a JPEG drawn at (x, y) inside the rectangle; a file
         * that is not there cannot be opened (06); one the decoder refuses shows nothing */
        int len;
        const uint8_t *path = sim_str_at(t, sr32(t, b + 60), &len);
        char name[256];
        SimFile *f;

        snprintf(name, sizeof(name), "%.*s", len, path ? (const char *)path : "");
        f = sim_file(t, name);
        if (!f) {
            return 0x06;
        }
        if (f->data->len <= 32) {
            return -1;                           /* too small to try: nothing drawn, nothing said */
        }
        if (!f->decoded) {
            f->decoded = true;
            f->px = sim_jpeg_decode(f->data->data, f->data->len, &f->w, &f->h);
            if (f->px && (int64_t)f->w * f->h * 2 > SIM_JPEG_BUFFER) {
                /* larger than the panel's picture buffer: its decoder would write past it (memory overrun, a
                 * panel that stops answering); drawn as nothing here, a deliberate difference */
                g_free(f->px);
                f->px = NULL;
                f->too_big = true;
            }
        }
        if (f->px) {
            SimPic p = { .w = f->w, .h = f->h, .px = f->px };

            sim_pic_draw(t, &p, r.x, r.y, 0, 0, r.w, r.h, r);
        } else if (!f->too_big) {
            sim_picture_error(t, r);
        }
        return -1;
    }
    case TY_COLPIC:
        sim_draw_colpic(t, id, r);
        return -1;
    }
    return -1;
}

/* ---- the page background, erasing, the redraw pass */

static void sim_page_draw(TjcSim *t)
{
    uint32_t b = t->mem[0];
    int sta = sr8(t, b + 60), v = sr16(t, b + 62);

    if (sta == 0) {
        if (!t->bg_snap) {
            memcpy(t->bg, t->fb, SIM_W * SIM_H * 2);   /* the screen as the page found it */
            t->bg_snap = true;
            t->bg_pic = -1;
        }
    } else if (sta == 1) {
        if (t->bg_colour != v || t->bg_pic != -2) {
            for (int i = 0; i < SIM_W * SIM_H; i++) {
                t->bg[i] = v;
            }
            t->bg_colour = v;
            t->bg_pic = -2;
        }
    } else if (t->bg_pic != v) {
        SimPic *p = sim_pic(t, v);

        memset(t->bg, 0, SIM_W * SIM_H * 2);
        if (p) {
            for (int y = 0; y < MIN(p->h, SIM_H); y++) {
                memcpy(t->bg + y * SIM_W, p->px + y * p->w, MIN(p->w, SIM_W) * 2);
            }
        }
        t->bg_pic = v;
    }
    memcpy(t->fb, t->bg, SIM_W * SIM_H * 2);
    sim_dirty(t, 0, 0, SIM_W, SIM_H);
    t->page_drawn = true;
    t->screen_unsure = false;
}

/* put the page background back under a rectangle */
static void sim_erase_rect(TjcSim *t, SimRect r)
{
    r = sim_isect(r, (SimRect){ 0, 0, SIM_W, SIM_H });
    if (!t->page_drawn || r.w <= 0 || r.h <= 0) {
        return;
    }
    for (int y = r.y; y < r.y + r.h; y++) {
        memcpy(t->fb + y * SIM_W + r.x, t->bg + y * SIM_W + r.x, r.w * 2);
    }
    sim_dirty(t, r.x, r.y, r.w, r.h);
}

/* erase every drawn component (not the page) touching `r`, and those touching them, marking them for redraw */
static void sim_cascade(TjcSim *t, SimRect r, int except)
{
    int n = 0;
    SimRect rr[SIM_MAXOBJ];

    rr[n++] = r;
    while (n) {
        SimRect cur = rr[--n];

        for (unsigned i = 1; i < t->nobj; i++) {
            uint32_t st = sim_state(t, i);

            if ((int)i == except || (st & (ST_VISUAL | ST_DRAWN)) != (ST_VISUAL | ST_DRAWN)) {
                continue;
            }
            SimRect o = sim_rect(t, i);
            if (!sim_overlap(o, cur)) {
                continue;
            }
            sim_erase_rect(t, o);
            sim_set_state(t, i, ST_PENDING, ST_DRAWN);
            if (n < SIM_MAXOBJ) {
                rr[n++] = o;
            }
        }
    }
}

/* Whether erasing and redrawing a component (with the cascade) would give back exactly the pixels there now, so that
 * an assignment of the value it already has may skip the work. After a redraw pass the screen is the page background
 * with every shown component composed on it in layer order (each change erases its area with everything touching it
 * and redraws them bottom to top), unless something was drawn straight onto it since, or something waiting to be
 * drawn touches the area. Then redoing it changes nothing, as long as none of the components involved sends a reply when it is
 * drawn (an external picture whose file is missing, a bad font or picture number). */
static bool sim_draw_replies(TjcSim *t, int id)
{
    uint32_t b = t->mem[id];

    switch (sim_type(t, id)) {
    case TY_EXPIC:
        return true;
    case TY_GMOV:
        return sim_anim_moved(t, id);            /* drawing it now would show another frame (SPEC 7.7) */
    case TY_BUTTON: case TY_TEXT: case TY_NUMBER: case TY_SLTEXT: {
        int sta = sr8(t, b + 56);

        return sr8(t, b + 61) >= t->nfonts ||
               ((sta == 0 || sta == 2) && (sr16(t, b + 62) >= t->npics ||
                                           (sim_type(t, id) == TY_BUTTON && sr16(t, b + 64) >= t->npics)));
    }
    }
    return false;
}

static bool sim_redraw_same(TjcSim *t, int id)
{
    uint8_t in[SIM_MAXOBJ] = { 0 };
    int todo[SIM_MAXOBJ], n = 0;

    if (id <= 0 || t->always_redraw || t->screen_unsure || !t->page_drawn || t->ref_stopped) {
        return false;
    }
    if ((sim_state(t, id) & (ST_VIS | ST_VISUAL | ST_DRAWN)) != (ST_VIS | ST_VISUAL | ST_DRAWN)) {
        return false;
    }
    if (sim_state(t, 0) & ST_PENDING) {
        return false;
    }
    in[id] = 1;
    todo[n++] = id;
    while (n) {
        int cur = todo[--n];
        SimRect r = sim_rect(t, cur);

        if (sim_draw_replies(t, cur)) {
            return false;
        }
        for (unsigned i = 1; i < t->nobj; i++) {
            uint32_t st = sim_state(t, i);

            if (in[i] || !(st & ST_VISUAL) || !sim_overlap(r, sim_rect(t, i))) {
                continue;
            }
            if ((st & (ST_PENDING | ST_VIS)) == (ST_PENDING | ST_VIS)) {
                return false;                    /* something waiting to be drawn here: the order would change */
            }
            if (st & ST_DRAWN) {
                in[i] = 1;
                todo[n++] = i;
            }
        }
    }
    return true;
}

/* a component must change on screen: erased with what it touches, and marked for redraw */
static void sim_invalidate(TjcSim *t, int id)
{
    uint32_t st = sim_state(t, id);

    if (t->ref_stopped) {
        sim_set_state(t, id, ST_PENDING, 0);    /* drawing is stopped: the screen stays as it is until ref_star */
        return;
    }
    if (id > 0 && (st & (ST_VISUAL | ST_DRAWN)) == (ST_VISUAL | ST_DRAWN)) {
        SimRect r = sim_rect(t, id);

        sim_erase_rect(t, r);
        sim_set_state(t, id, 0, ST_DRAWN);
        sim_cascade(t, r, id);
    }
    sim_set_state(t, id, ST_PENDING, 0);
}

static void sim_err_out(TjcSim *t, int code);

/* draw what is marked for redraw, in layer order */
static void sim_redraw(TjcSim *t)
{
    if (t->ref_stopped || t->page < 0) {
        return;
    }
    for (unsigned k = 0; k < t->nobj; k++) {
        int id = t->layer[k];
        uint32_t st = sim_state(t, id);
        int ty_;

        if (!(st & ST_PENDING)) {
            continue;
        }
        ty_ = sim_type(t, id);
        if (ty_ == TY_GMOV && (st & ST_VISUAL)) {
            int64_t run = t->run;

            sim_anim_drawn(t, id);               /* its clock moves on, shown or not (SPEC 7.7) */
            if (!(st & ST_VIS)) {
                sim_set_state(t, id, 0, ST_PENDING);
            }
            if (t->run != run) {
                if (st & ST_VIS) {
                    t->aph = sr8(t, t->mem[id] + 34);
                    sim_draw_one(t, id);
                    t->aph = 127;
                    sim_set_state(t, id, ST_DRAWN, ST_PENDING);
                }
                break;                           /* its play-finished code runs first; the pass goes on after it */
            }
            if (!(st & ST_VIS)) {
                continue;
            }
        }
        if (!(st & ST_VIS) || !(st & ST_VISUAL)) {
            sim_set_state(t, id, 0, ST_PENDING);
            continue;
        }
        if (id == 0) {
            sim_page_draw(t);
            for (unsigned i = 1; i < t->nobj; i++) {
                if (sim_state(t, i) & ST_VIS) {
                    sim_set_state(t, i, ST_PENDING, 0);
                }
            }
            sim_set_state(t, 0, ST_DRAWN, ST_PENDING);
            continue;
        }
        SimRect r = sim_rect(t, id);
        int aph = sr8(t, t->mem[id] + 34);
        if (ty_ == TY_HOTSPOT || aph == 0 || r.x >= SIM_W || r.y >= SIM_H || r.x + r.w <= 0 || r.y + r.h <= 0) {
            sim_set_state(t, id, ST_DRAWN, ST_PENDING);
            continue;
        }
        t->aph = aph;
        int err = sim_draw_one(t, id);
        t->aph = 127;
        sim_set_state(t, id, ST_DRAWN, ST_PENDING);
        if (err >= 0) {
            sim_err_out(t, err);
        }
    }
}
