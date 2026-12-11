/*
 * TJC X2 panel: the display side - the LCD controller at 0x40026000, the 2D engine at 0x40024000 and the screen as a
 * QEMU graphic console. Included by tjc_x2.c.
 *
 * Written from our own notes on how the panel firmware drives these blocks (tjc job). Both follow the register layout
 * of ST's published LTDC and DMA2D (RM0090), with the LCD controller's global registers 8 bytes lower and its first
 * layer at 0x30:
 *   LCD  0x00 sync size, 0x04 back porch, 0x08 active width, 0x0c total width (each: horizontal << 16 | vertical),
 *        0x10 global control (bit 0 on), 0x18 background colour, 0x1c reload (bit 0), 0x20 interrupt clear,
 *        0x24 interrupt enable; layer n at 0x30 + 0x30 n: +0 control (bit 0 on), +4/+8 window horizontal/vertical
 *        (stop << 16 | start), +0x10 pixel format, +0x14 constant alpha, +0x18 default colour, +0x20 frame buffer,
 *        +0x24 pitch << 16 | line length (bytes), +0x28 lines. The controller raises IRQ 48 once a frame while an
 *        interrupt is enabled; the firmware waits for it after changing the frame buffer.
 *   2D   0x00 control (bit 0 start, bits 17:16 mode: memory to memory, with pixel conversion, with blending, register
 *        to memory), 0x04 status (bit 1 transfer done; written ones clear), 0x08 status clear, 0x0c/0x10 foreground
 *        address/line offset, 0x14/0x18 background, 0x1c/0x24 foreground/background pixel format and alpha, 0x20/0x28
 *        their colours, 0x2c/0x30 their colour table addresses, 0x34 output format, 0x38 fill colour (8:8:8 in
 *        every output format, see d2_run), 0x3c/0x40 output address/line offset, 0x44 pixels per line << 16 | lines.
 * Addresses the engines see: SDRAM at 0xc0000000 (and 0), the serial flash window at 0x10000000 (read only).
 */

#define LCD_BASE        0x26000
#define LCD_IRQ         48
#define D2_BASE         0x24000
#define TJC_FRAME_NS    (NANOSECONDS_PER_SECOND / 60)

enum { PF_ARGB8888, PF_RGB888, PF_RGB565, PF_ARGB1555, PF_ARGB4444, PF_L8, PF_AL44, PF_AL88, PF_L4, PF_A8, PF_A4 };

static const uint8_t pf_bits[16] = { 32, 24, 16, 16, 16, 8, 8, 16, 4, 8, 4 };

static uint32_t lcd_reg(TjcX2 *s, hwaddr r)
{
    return s->regs[(LCD_BASE + r) / 4];
}

static uint32_t d2_reg(TjcX2 *s, hwaddr r)
{
    return s->regs[(D2_BASE + r) / 4];
}

/* host memory behind an address the bus masters use, or NULL; *room = bytes from there to the end of that memory */
static uint8_t *tjc_bus_ptr(TjcX2 *s, uint32_t a, bool write, uint32_t *room)
{
    uint8_t *ram = memory_region_get_ram_ptr(&s->sdram);
    uint32_t off;

    if (a < TJC_SDRAM_SIZE || (a >= 0xc0000000 && a < 0xc0000000 + TJC_SDRAM_SIZE)) {
        off = a & (TJC_SDRAM_SIZE - 1);
        *room = TJC_SDRAM_SIZE - off;
        return ram + off;
    }
    if (!write && a >= TJC_XIP_BASE && a - TJC_XIP_BASE < s->flash_size) {
        off = a - TJC_XIP_BASE;
        *room = s->flash_size - off;
        return s->flash + off;
    }
    return NULL;
}

/* ---- pixels: everything goes through ARGB8888 */

static uint32_t px_expand(uint32_t v, int bits)
{
    return bits == 4 ? v * 0x11 : bits == 5 ? (v << 3) | (v >> 2) : bits == 6 ? (v << 2) | (v >> 4) : v;
}

static uint32_t px_read(const uint8_t *p, unsigned idx, int pf, const uint32_t *clut, uint32_t colour)
{
    uint32_t v, a;

    switch (pf) {
    case PF_ARGB8888:
        return ldl_le_p(p + 4 * idx);
    case PF_RGB888:
        p += 3 * idx;
        return 0xff000000 | p[2] << 16 | p[1] << 8 | p[0];
    case PF_RGB565:
        v = lduw_le_p(p + 2 * idx);
        return 0xff000000 | px_expand(v >> 11, 5) << 16 | px_expand((v >> 5) & 0x3f, 6) << 8 | px_expand(v & 0x1f, 5);
    case PF_ARGB1555:
        v = lduw_le_p(p + 2 * idx);
        return ((v & 0x8000) ? 0xff000000 : 0) | px_expand((v >> 10) & 0x1f, 5) << 16 |
               px_expand((v >> 5) & 0x1f, 5) << 8 | px_expand(v & 0x1f, 5);
    case PF_ARGB4444:
        v = lduw_le_p(p + 2 * idx);
        return px_expand(v >> 12, 4) << 24 | px_expand((v >> 8) & 0xf, 4) << 16 | px_expand((v >> 4) & 0xf, 4) << 8 |
               px_expand(v & 0xf, 4);
    case PF_L8:
        return clut[p[idx]];
    case PF_AL44:
        v = p[idx];
        return (px_expand(v >> 4, 4) << 24) | (clut[v & 0xf] & 0xffffff);
    case PF_AL88:
        v = lduw_le_p(p + 2 * idx);
        return (v >> 8) << 24 | (clut[v & 0xff] & 0xffffff);
    case PF_L4:
        return clut[(p[idx / 2] >> ((idx & 1) ? 4 : 0)) & 0xf];
    case PF_A8:
        return (uint32_t)p[idx] << 24 | (colour & 0xffffff);
    case PF_A4:
        a = (p[idx / 2] >> ((idx & 1) ? 4 : 0)) & 0xf;
        return px_expand(a, 4) << 24 | (colour & 0xffffff);
    }
    return 0;
}

static void px_write(uint8_t *p, unsigned idx, int pf, uint32_t c)
{
    uint32_t a = c >> 24, r = (c >> 16) & 0xff, g = (c >> 8) & 0xff, b = c & 0xff;

    switch (pf) {
    case PF_ARGB8888:
        stl_le_p(p + 4 * idx, c);
        break;
    case PF_RGB888:
        p += 3 * idx;
        p[0] = b; p[1] = g; p[2] = r;
        break;
    case PF_RGB565:
        stw_le_p(p + 2 * idx, (r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
        break;
    case PF_ARGB1555:
        stw_le_p(p + 2 * idx, (a >= 0x80 ? 0x8000 : 0) | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3);
        break;
    case PF_ARGB4444:
        stw_le_p(p + 2 * idx, (a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | b >> 4);
        break;
    }
}


static uint32_t px_blend(uint32_t fg, uint32_t bg)
{
    uint32_t af = fg >> 24, ab = bg >> 24, mult = af * ab / 255, ao = af + ab - mult, out = 0;

    if (!ao) {
        return 0;
    }
    for (int sh = 0; sh < 24; sh += 8) {
        uint32_t cf = (fg >> sh) & 0xff, cb = (bg >> sh) & 0xff;

        out |= ((cf * af + cb * ab - cb * mult) / ao) << sh;
    }
    return out | ao << 24;
}

static uint32_t px_alpha(uint32_t c, uint32_t pfccr)
{
    uint32_t alpha = pfccr >> 24;

    switch ((pfccr >> 16) & 3) {
    case 1:
        return (c & 0xffffff) | alpha << 24;
    case 2:
        return (c & 0xffffff) | ((c >> 24) * alpha / 255) << 24;
    }
    return c;
}

/* ---- the 2D engine */

static void d2_load_clut(TjcX2 *s, int layer)
{
    uint32_t pfccr = d2_reg(s, layer ? 0x24 : 0x1c), addr = d2_reg(s, layer ? 0x30 : 0x2c), room;
    unsigned n = ((pfccr >> 8) & 0xff) + 1;
    bool rgb888 = pfccr & 0x10;
    uint8_t *p = tjc_bus_ptr(s, addr, false, &room);

    if (!p || room < n * (rgb888 ? 3 : 4)) {
        qemu_log_mask(LOG_GUEST_ERROR, "tjc: 2D colour table at 0x%08x not in memory\n", addr);
        return;
    }
    for (unsigned i = 0; i < n; i++) {
        s->d2_clut[layer][i] = px_read(p, i, rgb888 ? PF_RGB888 : PF_ARGB8888, NULL, 0);
    }
}

static void d2_run(TjcX2 *s)
{
    uint32_t cr = d2_reg(s, 0x00), mode = (cr >> 16) & 3, nlr = d2_reg(s, 0x44);
    unsigned w = (nlr >> 16) & 0x3fff, h = nlr & 0xffff;
    int opf = d2_reg(s, 0x34) & 7;
    uint32_t fpf = d2_reg(s, 0x1c), bpf = d2_reg(s, 0x24);
    uint32_t oaddr = d2_reg(s, 0x3c), faddr = d2_reg(s, 0x0c), baddr = d2_reg(s, 0x14);
    unsigned oor = d2_reg(s, 0x40) & 0x3fff, foo = d2_reg(s, 0x10) & 0x3fff, boo = d2_reg(s, 0x18) & 0x3fff;
    /*
     * The fill colour (0x38) is 8 bits each of red, green and blue (bits 23:16, 15:8, 7:0) whatever
     * the output format, unlike ST's DMA2D, whose register holds the colour in the output format
     * (RM0090, DMA2D_OCOLR: RGB565 in bits 15:0). The panel firmware's fill (QIDI's build, fn
     * 0x1ddf4) is handed an RGB565 colour, writes it as it is where it fills by itself (rectangles
     * less than 4 pixels wide), and for the engine sets the output format to RGB565 and widens the
     * colour first (fn 0x18230: r * 255 / 31 << 16 | g * 255 / 63 << 8 | b * 255 / 31). Read as
     * RGB565, red came out black and green yellow. Bits 31:24 are taken as alpha, as in ST's
     * ARGB8888 layout; the firmware leaves them 0 and never fills in a format with alpha.
     */
    uint32_t room, fill = d2_reg(s, 0x38);
    uint8_t *out = tjc_bus_ptr(s, oaddr, true, &room);
    uint8_t *fg = NULL, *bg = NULL;

    if (opf > PF_ARGB4444) {
        opf = PF_RGB565;
    }
    if (!out || (uint64_t)((w + oor) * h) * pf_bits[opf] / 8 > room) {
        qemu_log_mask(LOG_GUEST_ERROR, "tjc: 2D output 0x%08x (%ux%u) not in memory\n", oaddr, w, h);
        return;
    }
    if (mode != 3) {
        fg = tjc_bus_ptr(s, faddr, false, &room);
        if (!fg) {
            qemu_log_mask(LOG_GUEST_ERROR, "tjc: 2D foreground 0x%08x not in memory\n", faddr);
            return;
        }
    }
    if (mode == 2) {
        bg = tjc_bus_ptr(s, baddr, false, &room);
        if (!bg) {
            qemu_log_mask(LOG_GUEST_ERROR, "tjc: 2D background 0x%08x not in memory\n", baddr);
            return;
        }
    }
    for (unsigned y = 0; y < h; y++) {
        uint8_t *orow = out + (uint64_t)y * (w + oor) * pf_bits[opf] / 8;
        uint8_t *frow = fg ? fg + (uint64_t)y * (w + foo) * pf_bits[fpf & 0xf] / 8 : NULL;
        uint8_t *brow = bg ? bg + (uint64_t)y * (w + boo) * pf_bits[bpf & 0xf] / 8 : NULL;

        for (unsigned x = 0; x < w; x++) {
            uint32_t c;

            switch (mode) {
            case 0:                                    /* plain copy: in the output format */
                memcpy(orow + x * pf_bits[opf] / 8, frow + x * pf_bits[opf] / 8, pf_bits[opf] / 8);
                continue;
            case 1:
                c = px_alpha(px_read(frow, x, fpf & 0xf, s->d2_clut[0], d2_reg(s, 0x20)), fpf);
                break;
            case 2:
                c = px_blend(px_alpha(px_read(frow, x, fpf & 0xf, s->d2_clut[0], d2_reg(s, 0x20)), fpf),
                             px_alpha(px_read(brow, x, bpf & 0xf, s->d2_clut[1], d2_reg(s, 0x28)), bpf));
                break;
            default:
                c = fill;
                break;
            }
            px_write(orow, x, opf, c);
        }
    }
}

static void d2_write(TjcX2 *s, hwaddr r, uint32_t v)
{
    switch (r) {
    case 0x04:
    case 0x08:                                         /* status: written ones clear */
        s->d2_isr &= ~v;
        return;
    case 0x1c:
    case 0x24:
        s->regs[(D2_BASE + r) / 4] = v & ~0x20;
        if (v & 0x20) {                                /* load the colour table */
            d2_load_clut(s, r == 0x24);
        }
        return;
    case 0x00:
        s->regs[(D2_BASE + r) / 4] = v & ~1;
        if (v & 1) {
            d2_run(s);
            s->d2_isr |= 2;
        }
        return;
    }
    s->regs[(D2_BASE + r) / 4] = v;
}

/* ---- the LCD controller */

static void lcd_frame(void *opaque)
{
    TjcX2 *s = opaque;

    if ((lcd_reg(s, 0x10) & 1) && lcd_reg(s, 0x24)) {
        qemu_irq_raise(s->lcd_irq);
    }
    timer_mod(s->lcd_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + TJC_FRAME_NS);
}

static void lcd_write(TjcX2 *s, hwaddr r, uint32_t v)
{
    s->regs[(LCD_BASE + r) / 4] = v;
    if (r == 0x20) {                                   /* interrupt clear */
        qemu_irq_lower(s->lcd_irq);
    }
}

static void lcd_size(TjcX2 *s, unsigned *w, unsigned *h)
{
    uint32_t bp = lcd_reg(s, 0x04), aw = lcd_reg(s, 0x08);

    *w = ((aw >> 16) & 0xfff) - ((bp >> 16) & 0xfff);
    *h = (aw & 0x7ff) - (bp & 0x7ff);
    if (!(lcd_reg(s, 0x10) & 1) || *w < 16 || *w > 2048 || *h < 16 || *h > 2048) {
        *w = 800;
        *h = 480;
    }
}

static void lcd_draw_layer(TjcX2 *s, int n, uint32_t *dst, unsigned dw, unsigned dh)
{
    hwaddr l = 0x30 + 0x30 * n;
    uint32_t ctrl = lcd_reg(s, l), wh = lcd_reg(s, l + 4), wv = lcd_reg(s, l + 8), pf = lcd_reg(s, l + 0x10) & 7;
    uint32_t calpha = lcd_reg(s, l + 0x14) & 0xff, fb = lcd_reg(s, l + 0x20), pitch = (lcd_reg(s, l + 0x24) >> 16) & 0x1fff;
    uint32_t lines = lcd_reg(s, l + 0x28) & 0x7ff, bp = lcd_reg(s, 0x04), room;
    int x0 = (int)(wh & 0xfff) - (int)((bp >> 16) & 0xfff) - 1, x1 = (int)((wh >> 16) & 0xfff) - (int)((bp >> 16) & 0xfff);
    int y0 = (int)(wv & 0x7ff) - (int)(bp & 0x7ff) - 1, y1 = (int)((wv >> 16) & 0x7ff) - (int)(bp & 0x7ff);
    uint8_t *p;

    if (!(ctrl & 1)) {
        return;
    }
    p = tjc_bus_ptr(s, fb, false, &room);
    if (!p) {
        return;
    }
    x0 = MAX(x0, 0);
    y0 = MAX(y0, 0);
    x1 = MIN(x1, (int)dw);
    y1 = MIN(y1, (int)dh);
    for (int y = y0; y < y1 && (unsigned)(y - y0) < lines; y++) {
        uint8_t *row = p + (uint64_t)(y - y0) * pitch;

        if ((uint64_t)(y - y0 + 1) * pitch > room) {
            break;
        }
        for (int x = x0; x < x1; x++) {
            uint32_t c = px_read(row, x - x0, pf, s->d2_clut[0], 0);

            c = (c & 0xffffff) | ((c >> 24) * calpha / 255) << 24;
            dst[y * dw + x] = px_blend(c, dst[y * dw + x] | 0xff000000);
        }
    }
}

static bool lcd_update(void *opaque)
{
    TjcX2 *s = opaque;
    DisplaySurface *surf = qemu_console_surface(s->con);
    unsigned w, h;
    uint32_t bg = lcd_reg(s, 0x18) & 0xffffff;

    lcd_size(s, &w, &h);
    if (!surf || surface_width(surf) != w || surface_height(surf) != h) {
        qemu_console_resize(s->con, w, h);
        surf = qemu_console_surface(s->con);
    }
    if (!s->lcd_buf || s->lcd_w != w || s->lcd_h != h) {
        g_free(s->lcd_buf);
        s->lcd_buf = g_new(uint32_t, w * h);
        s->lcd_w = w;
        s->lcd_h = h;
    }
    for (unsigned i = 0; i < w * h; i++) {
        s->lcd_buf[i] = bg;
    }
    if (lcd_reg(s, 0x10) & 1) {
        lcd_draw_layer(s, 0, s->lcd_buf, w, h);
        lcd_draw_layer(s, 1, s->lcd_buf, w, h);
    }
    for (unsigned y = 0; y < h; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)surface_data(surf) + y * surface_stride(surf));

        for (unsigned x = 0; x < w; x++) {
            row[x] = s->lcd_buf[y * w + x] & 0xffffff;
        }
    }
    qemu_console_update_full(s->con);
    return true;
}

static void lcd_invalidate(void *opaque)
{
}

static const GraphicHwOps lcd_ops = {
    .invalidate = lcd_invalidate,
    .gfx_update = lcd_update,
};

static void tjc_display_init(TjcX2 *s, DeviceState *dev, DeviceState *armv7m)
{
    s->lcd_irq = qdev_get_gpio_in(armv7m, LCD_IRQ);
    s->con = qemu_graphic_console_create(dev, 0, &lcd_ops, s);
    qemu_console_resize(s->con, 800, 480);
    s->lcd_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, lcd_frame, s);
    timer_mod(s->lcd_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + TJC_FRAME_NS);
}
