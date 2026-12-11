/*
 * TJC X2 panel, simulated: a small baseline JPEG decoder for external pictures (the thumbnails the printer writes into
 * the panel's RAM file system). Included by tjc_x2_sim.c.inc. Written from the JPEG standard (ITU-T T.81); it takes
 * what the panel takes: baseline (SOF0) only, one or three components, sampling 1x1, 2x1 or 2x2, restart intervals.
 * Its own rounding: pixels may differ by a few levels from the panel's decoder, which the tests allow for.
 */

typedef struct SimJpeg {
    const uint8_t *p;
    size_t n, pos;
    uint32_t bits;
    int nbits;
    bool marker_hit, overrun;           /* overrun: the scan ran past the data (a file cut off) */
    uint16_t q[4][64];
    struct {
        uint8_t len[17];                /* codes of each length 1..16 */
        uint8_t val[256];
        int mincode[17], maxcode[18], valptr[17];
    } ht[2][4];                         /* Huffman tables: [DC, AC][table] */
    int w, h, ncomp, hmax, vmax, restart;
    struct {
        int id, hs, vs, tq, td, ta, pred;
        uint8_t *plane;                 /* its samples, (blocks across * 8) wide */
        int pw, ph;
    } c[3];
} SimJpeg;

static const uint8_t sim_zigzag[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21,
    28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54,
    47, 55, 62, 63,
};

static int sim_jpeg_bit(SimJpeg *j)
{
    if (!j->nbits) {
        uint8_t b = 0;

        if (j->pos >= j->n) {
            j->overrun = true;
        }
        if (!j->marker_hit && j->pos < j->n) {
            b = j->p[j->pos++];
            if (b == 0xff) {
                uint8_t nx = j->pos < j->n ? j->p[j->pos] : 0;

                if (nx == 0) {
                    j->pos++;
                } else {
                    j->marker_hit = true;       /* a marker: zeros from here on */
                    j->pos--;
                    b = 0;
                }
            }
        }
        j->bits = b;
        j->nbits = 8;
    }
    j->nbits--;
    return (j->bits >> j->nbits) & 1;
}

static int sim_jpeg_bits(SimJpeg *j, int n)
{
    int v = 0;

    while (n--) {
        v = v << 1 | sim_jpeg_bit(j);
    }
    return v;
}

static int sim_jpeg_huff(SimJpeg *j, int cls, int tab)
{
    int code = 0;

    for (int l = 1; l <= 16; l++) {
        code = code << 1 | sim_jpeg_bit(j);
        if (code <= j->ht[cls][tab].maxcode[l]) {
            return j->ht[cls][tab].val[j->ht[cls][tab].valptr[l] + code - j->ht[cls][tab].mincode[l]];
        }
    }
    return -1;
}

static int sim_jpeg_extend(int v, int t)
{
    return t && v < (1 << (t - 1)) ? v - (1 << t) + 1 : v;
}

/* the inverse DCT of one block, into 8-bit samples */
static void sim_jpeg_idct(const int *in, uint8_t *out, int stride)
{
    static double cosv[8][8];
    static bool ready;
    double tmp[64];

    if (!ready) {
        for (int x = 0; x < 8; x++) {
            for (int u = 0; u < 8; u++) {
                cosv[x][u] = (u ? 1.0 : (1.0 / G_SQRT2)) * cos((2 * x + 1) * u * G_PI / 16) / 2;
            }
        }
        ready = true;
    }
    for (int y = 0; y < 8; y++) {
        for (int u = 0; u < 8; u++) {
            double s = 0;

            for (int v = 0; v < 8; v++) {
                s += cosv[y][v] * in[v * 8 + u];
            }
            tmp[y * 8 + u] = s;
        }
    }
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            double s = 0;

            for (int u = 0; u < 8; u++) {
                s += cosv[x][u] * tmp[y * 8 + u];
            }
            int v = (int)lround(s) + 128;
            out[y * stride + x] = v < 0 ? 0 : v > 255 ? 255 : v;
        }
    }
}

static bool sim_jpeg_block(SimJpeg *j, int ci, uint8_t *out, int stride)
{
    int coef[64] = { 0 }, t, k;

    t = sim_jpeg_huff(j, 0, j->c[ci].td);
    if (t < 0) {
        return false;
    }
    j->c[ci].pred += sim_jpeg_extend(sim_jpeg_bits(j, t), t);
    coef[0] = j->c[ci].pred * j->q[j->c[ci].tq][0];
    for (k = 1; k < 64;) {
        int rs = sim_jpeg_huff(j, 1, j->c[ci].ta), r, s;

        if (rs < 0) {
            return false;
        }
        r = rs >> 4;
        s = rs & 15;
        if (!s) {
            if (r != 15) {
                break;
            }
            k += 16;
            continue;
        }
        k += r;
        if (k > 63) {
            return false;
        }
        coef[sim_zigzag[k]] = sim_jpeg_extend(sim_jpeg_bits(j, s), s) * j->q[j->c[ci].tq][k];
        k++;
    }
    sim_jpeg_idct(coef, out, stride);
    return true;
}

/* decode a JPEG file into RGB565 (*w x *h, g_free it); NULL if it is not one the panel would take */
static uint16_t *sim_jpeg_decode(const uint8_t *p, size_t n, int *w, int *h)
{
    SimJpeg *j = g_new0(SimJpeg, 1);
    uint16_t *out = NULL;
    bool sof = false;

    j->p = p;
    j->n = n;
    if (n < 4 || p[0] != 0xff || p[1] != 0xd8) {
        goto done;
    }
    j->pos = 2;
    while (j->pos + 4 <= n) {
        uint8_t m;
        size_t len, seg;

        if (p[j->pos] != 0xff) {
            j->pos++;
            continue;
        }
        m = p[j->pos + 1];
        if (m == 0xff) {
            j->pos++;
            continue;
        }
        if (m == 0xd8 || m == 0x01 || (m >= 0xd0 && m <= 0xd7)) {
            j->pos += 2;
            continue;
        }
        if (m == 0xd9) {
            break;
        }
        len = p[j->pos + 2] << 8 | p[j->pos + 3];
        seg = j->pos + 4;
        if (len < 2 || j->pos + 2 + len > n) {
            goto done;
        }
        switch (m) {
        case 0xdb:                               /* quantisation tables */
            for (size_t i = seg; i < j->pos + 2 + len;) {
                int pq = p[i] >> 4, tq = p[i] & 3;

                i++;
                for (int k = 0; k < 64; k++) {
                    j->q[tq][k] = pq ? (p[i + 2 * k] << 8 | p[i + 2 * k + 1]) : p[i + k];
                }
                i += pq ? 128 : 64;
            }
            break;
        case 0xc4:                               /* Huffman tables */
            for (size_t i = seg; i < j->pos + 2 + len;) {
                int tc = (p[i] >> 4) & 1, th = p[i] & 3, total = 0, code = 0, vp = 0;

                i++;
                for (int l = 1; l <= 16; l++) {
                    j->ht[tc][th].len[l] = p[i + l - 1];
                    total += p[i + l - 1];
                }
                i += 16;
                if (total > 256) {
                    goto done;
                }
                memcpy(j->ht[tc][th].val, p + i, total);
                i += total;
                for (int l = 1; l <= 16; l++) {
                    int cnt = j->ht[tc][th].len[l];

                    j->ht[tc][th].valptr[l] = vp;
                    j->ht[tc][th].mincode[l] = code;
                    code += cnt;
                    vp += cnt;
                    j->ht[tc][th].maxcode[l] = cnt ? code - 1 : -1;
                    code <<= 1;
                }
            }
            break;
        case 0xdd:
            j->restart = p[seg] << 8 | p[seg + 1];
            break;
        case 0xc0:                               /* baseline: the only kind taken */
            j->h = p[seg + 1] << 8 | p[seg + 2];
            j->w = p[seg + 3] << 8 | p[seg + 4];
            j->ncomp = p[seg + 5];
            if (p[seg] != 8 || !j->w || !j->h || (j->ncomp != 1 && j->ncomp != 3) || j->w > 4096 || j->h > 4096) {
                goto done;
            }
            for (int c = 0; c < j->ncomp; c++) {
                j->c[c].id = p[seg + 6 + 3 * c];
                j->c[c].hs = p[seg + 7 + 3 * c] >> 4;
                j->c[c].vs = p[seg + 7 + 3 * c] & 15;
                j->c[c].tq = p[seg + 8 + 3 * c] & 3;
                j->hmax = MAX(j->hmax, j->c[c].hs);
                j->vmax = MAX(j->vmax, j->c[c].vs);
            }
            if (!(j->hmax == 1 && j->vmax == 1) && !(j->hmax == 2 && j->vmax == 1) &&
                !(j->hmax == 2 && j->vmax == 2)) {
                goto done;
            }
            for (int c = 1; c < j->ncomp; c++) {
                if (j->c[c].hs != 1 || j->c[c].vs != 1) {
                    goto done;
                }
            }
            sof = true;
            break;
        case 0xc1: case 0xc2: case 0xc3: case 0xc5: case 0xc6: case 0xc7: case 0xc9: case 0xca: case 0xcb:
        case 0xcd: case 0xce: case 0xcf:
            goto done;                           /* not baseline: refused */
        case 0xda: {                             /* the scan */
            int mw = 8 * j->hmax, mh = 8 * j->vmax, mx = (j->w + mw - 1) / mw, my = (j->h + mh - 1) / mh, left;

            if (!sof || p[seg] != j->ncomp) {
                goto done;
            }
            for (int c = 0; c < j->ncomp; c++) {
                int td = p[seg + 2 + 2 * c] >> 4, ta = p[seg + 2 + 2 * c] & 15;

                j->c[c].td = td & 3;
                j->c[c].ta = ta & 3;
                j->c[c].pw = mx * j->c[c].hs * 8;
                j->c[c].ph = my * j->c[c].vs * 8;
                j->c[c].plane = g_malloc0(j->c[c].pw * j->c[c].ph);
            }
            j->pos = j->pos + 2 + len;
            left = j->restart;
            for (int by = 0; by < my; by++) {
                for (int bx = 0; bx < mx; bx++) {
                    if (j->restart && !left--) {
                        /* a restart marker: byte-align, skip it, reset the predictors */
                        j->nbits = 0;
                        j->marker_hit = false;
                        if (j->pos + 1 < n && p[j->pos] == 0xff && p[j->pos + 1] >= 0xd0 && p[j->pos + 1] <= 0xd7) {
                            j->pos += 2;
                        }
                        for (int c = 0; c < j->ncomp; c++) {
                            j->c[c].pred = 0;
                        }
                        left = j->restart - 1;
                    }
                    for (int c = 0; c < j->ncomp; c++) {
                        for (int v = 0; v < j->c[c].vs; v++) {
                            for (int u = 0; u < j->c[c].hs; u++) {
                                int x = (bx * j->c[c].hs + u) * 8, y = (by * j->c[c].vs + v) * 8;

                                if (!sim_jpeg_block(j, c, j->c[c].plane + y * j->c[c].pw + x, j->c[c].pw)) {
                                    goto done;
                                }
                            }
                        }
                    }
                }
            }
            if (j->overrun) {
                goto done;                       /* cut off or damaged: the panel shows its error text */
            }
            out = g_new(uint16_t, j->w * j->h);
            for (int y = 0; y < j->h; y++) {
                for (int x = 0; x < j->w; x++) {
                    int Y = j->c[0].plane[y * j->c[0].pw + x], r, g, b;

                    if (j->ncomp == 3) {
                        int cx = x * j->c[1].hs / j->hmax, cy = y * j->c[1].vs / j->vmax;
                        double cb = j->c[1].plane[cy * j->c[1].pw + cx] - 128.0;
                        double cr = j->c[2].plane[cy * j->c[2].pw + cx] - 128.0;

                        r = (int)lround(Y + 1.402 * cr);
                        g = (int)lround(Y - 0.344136 * cb - 0.714136 * cr);
                        b = (int)lround(Y + 1.772 * cb);
                    } else {
                        r = g = b = Y;
                    }
                    r = r < 0 ? 0 : r > 255 ? 255 : r;
                    g = g < 0 ? 0 : g > 255 ? 255 : g;
                    b = b < 0 ? 0 : b > 255 ? 255 : b;
                    out[y * j->w + x] = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3;
                }
            }
            *w = j->w;
            *h = j->h;
            goto done;
        }
        }
        j->pos += 2 + len;
    }
done:
    for (int c = 0; c < 3; c++) {
        g_free(j->c[c].plane);
    }
    g_free(j);
    return out;
}
