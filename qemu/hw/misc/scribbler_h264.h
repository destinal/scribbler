/*
 * H.264 pictures that are cheap to make: what the emulated cameras and video encoders put out
 * where the printer's software wants H.264.
 *
 * A real encoder searches for motion; this one never does.  Each macroblock is either sent
 * again from scratch or not at all (P_Skip: "as in the last picture"), so a still printer
 * costs a few bytes a picture.  Sent from scratch is Intra 16x16 (DC prediction) with its
 * residual transformed and quantised as a camera's encoder would (lossy, at the stream's
 * QP), or its raw samples (I_PCM, exact, as the X2000 encoder's P pictures still are).  Each
 * picture has a budget of bytes (a hardware encoder's output buffer, a camera's bit rate);
 * macroblocks that do not fit wait for a later picture, the oldest first, so a changed scene
 * is whole again within a few pictures.  In an IDR picture, where every macroblock must be
 * coded, those that do not fit are a prediction from their neighbours with no residual: a
 * smear for a picture or two, sent properly next time.
 *
 * Both entropy coders of the standard are here: CAVLC (a camera's own stream, which says
 * Baseline profile) and CABAC (the X2000's encoder, whose driver writes Main-profile headers
 * and leaves the slice data to the hardware).  The headers are the caller's.
 *
 * Written from ITU-T H.264 (08/2021): 7.3.4-7.3.5 (slice data, macroblock layer), 9.2
 * (CAVLC coeff_token), 9.3 (CABAC: binarisation, context indices and initialisation,
 * the arithmetic encoder of 9.3.4.2-9.3.4.6).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SCRIBBLER_H264_H
#define SCRIBBLER_H264_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* a macroblock: skipped, raw samples, predicted with no residual, predicted with its residual */
enum { H264_SKIP, H264_PCM, H264_PRED, H264_INTRA };

/* ---- the output: bits, bytes, emulation prevention ---- */

typedef struct H264Out {
    uint8_t *buf;
    size_t cap, len;            /* len counts on past cap: the caller sees what would have been */
    uint32_t acc;
    int nbits;                  /* bits in acc that are not a whole byte yet */
    int zeros;                  /* zero bytes just written: two, and a byte below 4 gets an 0x03 first */
    bool escape;
} H264Out;

static inline void h264_out_init(H264Out *o, uint8_t *buf, size_t cap, bool escape)
{
    memset(o, 0, sizeof(*o));
    o->buf = buf;
    o->cap = cap;
    o->escape = escape;
}

static inline void h264_emit(H264Out *o, uint8_t b)
{
    if (o->len < o->cap) {
        o->buf[o->len] = b;
    }
    o->len++;
}

static inline void h264_byte(H264Out *o, uint8_t b)
{
    if (o->escape && o->zeros >= 2 && b <= 3) {
        h264_emit(o, 3);
        o->zeros = 0;
    }
    h264_emit(o, b);
    o->zeros = b ? 0 : o->zeros + 1;
}

static inline void h264_bits(H264Out *o, uint32_t v, int n)
{
    while (n > 0) {
        int take = n > 8 ? 8 : n;

        n -= take;
        o->acc = o->acc << take | ((v >> n) & ((1u << take) - 1));
        o->nbits += take;
        if (o->nbits >= 8) {
            o->nbits -= 8;
            h264_byte(o, o->acc >> o->nbits);
            o->acc &= (1u << o->nbits) - 1;
        }
    }
}

static inline void h264_ue(H264Out *o, uint32_t v)
{
    uint32_t x = v + 1;
    int n = 0;

    while (x >> (n + 1)) {
        n++;
    }
    h264_bits(o, 0, n);
    h264_bits(o, x, n + 1);
}

static inline void h264_se(H264Out *o, int v)
{
    h264_ue(o, v > 0 ? 2 * v - 1 : -2 * v);
}

static inline bool h264_aligned(H264Out *o)
{
    return o->nbits == 0;
}

static inline void h264_align_zero(H264Out *o)
{
    if (o->nbits) {
        h264_bits(o, 0, 8 - o->nbits);
    }
}

/* rbsp_trailing_bits: the stop bit, then zeros to the byte */
static inline void h264_trailing(H264Out *o)
{
    h264_bits(o, 1, 1);
    h264_align_zero(o);
}

/* ---- pictures: where the samples come from, what the decoder has ---- */

/* A picture in 4:2:0: chroma planar (cstep 1, u and v apart) or interleaved (cstep 2) */
typedef struct H264Src {
    const uint8_t *y, *u, *v;
    int ystride, cstride, cstep;
} H264Src;

/*
 * What each macroblock of the decoder's picture was last coded from (planar), and whether it
 * was coded from that at all: exact (raw samples), or a residual's approximation of it (an IDR
 * picture's Intra 16x16) - not a prediction alone, which is sent again.
 */
typedef struct H264Ref {
    int mbw, mbh;
    uint8_t *y, *u, *v;
    uint8_t *exact;
    unsigned next;              /* where the next search for macroblocks to send begins */
    bool valid;
    /* the decoder's picture itself (a lossy coder's: what it predicts from), and each macroblock's coefficient counts */
    uint8_t *ry, *ru, *rv;
    uint8_t (*nnz)[24];
} H264Ref;

static inline void h264_ref_free(H264Ref *r)
{
    free(r->y);
    free(r->exact);
    free(r->ry);
    free(r->nnz);
    memset(r, 0, sizeof(*r));
}

static inline void h264_ref_size(H264Ref *r, int mbw, int mbh)
{
    size_t luma = (size_t)mbw * mbh * 256;

    if (r->y && r->mbw == mbw && r->mbh == mbh) {
        return;
    }
    h264_ref_free(r);
    r->mbw = mbw;
    r->mbh = mbh;
    r->y = calloc(luma * 3 / 2, 1);
    r->u = r->y + luma;
    r->v = r->u + luma / 4;
    r->exact = calloc((size_t)mbw * mbh, 1);
    r->ry = calloc(luma * 3 / 2, 1);
    r->ru = r->ry + luma;
    r->rv = r->ru + luma / 4;
    r->nnz = calloc((size_t)mbw * mbh, sizeof(*r->nnz));
}

static inline uint8_t h264_src_c(const H264Src *s, const uint8_t *p, int x, int y)
{
    return p[y * s->cstride + x * s->cstep];
}

static inline bool h264_mb_same(const H264Ref *r, const H264Src *s, int mx, int my)
{
    int w = r->mbw * 16, i, j;

    for (j = 0; j < 16; j++) {
        if (memcmp(r->y + (my * 16 + j) * w + mx * 16, s->y + (my * 16 + j) * s->ystride + mx * 16, 16)) {
            return false;
        }
    }
    for (j = 0; j < 8; j++) {
        for (i = 0; i < 8; i++) {
            int x = mx * 8 + i, y = my * 8 + j;

            if (r->u[y * (w / 2) + x] != h264_src_c(s, s->u, x, y) ||
                r->v[y * (w / 2) + x] != h264_src_c(s, s->v, x, y)) {
                return false;
            }
        }
    }
    return true;
}

/*
 * What each macroblock of the next picture is (kinds[]), within `budget` bytes of slice data:
 * an IDR picture codes them all (I_PCM as far as the budget goes, the rest predicted); a P
 * picture sends what changed or is not exact yet, the rest skipped.
 */
#define H264_PCM_COST       400     /* 384 samples, the macroblock's bits, room for escapes */
#define H264_INTRA_COST     48      /* Intra 16x16 with its residual: what a macroblock costs, about (QP 28) */

/*
 * The same, sending each as `kind` (H264_PCM or H264_INTRA) at about `cost` bytes.  Lossy
 * Intra 16x16 costs too unevenly to plan exactly: its IDR pictures plan every macroblock, and
 * the coder itself predicts what no longer fits (h264_cavlc_slice_data()).
 */
static inline void h264_plan_as(H264Ref *r, const H264Src *s, bool idr, size_t budget, uint8_t *kinds, int kind, size_t cost)
{
    unsigned n = r->mbw * r->mbh, i, sent = 0;
    size_t fixed = n / 4 + 64, room = budget > fixed ? (budget - fixed) / cost : 0;
    unsigned at = r->next % n;

    for (i = 0; i < n; i++) {
        kinds[i] = idr ? H264_PRED : H264_SKIP;
    }
    for (i = 0; i < n && sent < room; i++) {
        unsigned mb = (at + i) % n;
        int mx = mb % r->mbw, my = mb / r->mbw;

        if (idr || !r->valid || !r->exact[mb] || !h264_mb_same(r, s, mx, my)) {
            kinds[mb] = kind;
            sent += !(idr && kind == H264_INTRA);
            r->next = mb + 1;
        }
    }
}

static inline void h264_plan(H264Ref *r, const H264Src *s, bool idr, size_t budget, uint8_t *kinds)
{
    h264_plan_as(r, s, idr, budget, kinds, H264_PCM, H264_PCM_COST);
}

/* The decoder's picture after this one */
static inline void h264_ref_update(H264Ref *r, const H264Src *s, const uint8_t *kinds)
{
    int w = r->mbw * 16, mx, my, i, j;

    for (my = 0; my < r->mbh; my++) {
        for (mx = 0; mx < r->mbw; mx++) {
            unsigned mb = my * r->mbw + mx;

            if (kinds[mb] == H264_PRED) {
                r->exact[mb] = 0;
            }
            if (kinds[mb] != H264_PCM && kinds[mb] != H264_INTRA) {
                continue;
            }
            r->exact[mb] = 1;
            for (j = 0; j < 16; j++) {
                memcpy(r->y + (my * 16 + j) * w + mx * 16, s->y + (my * 16 + j) * s->ystride + mx * 16, 16);
            }
            for (j = 0; j < 8; j++) {
                for (i = 0; i < 8; i++) {
                    int x = mx * 8 + i, y = my * 8 + j;

                    r->u[y * (w / 2) + x] = h264_src_c(s, s->u, x, y);
                    r->v[y * (w / 2) + x] = h264_src_c(s, s->v, x, y);
                }
            }
        }
    }
    r->valid = true;
}

/* pcm_sample_luma[256], then chroma Cb[64], Cr[64], each in raster order */
static inline void h264_pcm_samples(H264Out *o, const H264Src *s, int mx, int my)
{
    int i, j;

    for (j = 0; j < 16; j++) {
        for (i = 0; i < 16; i++) {
            h264_byte(o, s->y[(my * 16 + j) * s->ystride + mx * 16 + i]);
        }
    }
    for (j = 0; j < 8; j++) {
        for (i = 0; i < 8; i++) {
            h264_byte(o, h264_src_c(s, s->u, mx * 8 + i, my * 8 + j));
        }
    }
    for (j = 0; j < 8; j++) {
        for (i = 0; i < 8; i++) {
            h264_byte(o, h264_src_c(s, s->v, mx * 8 + i, my * 8 + j));
        }
    }
}

/* ---- CABAC ---- */

static const uint8_t h264_range_lps[64][4] = {
    {128, 176, 208, 240}, {128, 167, 197, 227}, {128, 158, 187, 216}, {123, 150, 178, 205},
    {116, 142, 169, 195}, {111, 135, 160, 185}, {105, 128, 152, 175}, {100, 122, 144, 166},
    { 95, 116, 137, 158}, { 90, 110, 130, 150}, { 85, 104, 123, 142}, { 81,  99, 117, 135},
    { 77,  94, 111, 128}, { 73,  89, 105, 122}, { 69,  85, 100, 116}, { 66,  80,  95, 110},
    { 62,  76,  90, 104}, { 59,  72,  86,  99}, { 56,  69,  81,  94}, { 53,  65,  77,  89},
    { 51,  62,  73,  85}, { 48,  59,  69,  80}, { 46,  56,  66,  76}, { 43,  53,  63,  72},
    { 41,  50,  59,  69}, { 39,  48,  56,  65}, { 37,  45,  54,  62}, { 35,  43,  51,  59},
    { 33,  41,  48,  56}, { 32,  39,  46,  53}, { 30,  37,  43,  50}, { 29,  35,  41,  48},
    { 27,  33,  39,  45}, { 26,  31,  37,  43}, { 24,  30,  35,  41}, { 23,  28,  33,  39},
    { 22,  27,  32,  37}, { 21,  26,  30,  35}, { 20,  24,  29,  33}, { 19,  23,  27,  31},
    { 18,  22,  26,  30}, { 17,  21,  25,  28}, { 16,  20,  23,  27}, { 15,  19,  22,  25},
    { 14,  18,  21,  24}, { 14,  17,  20,  23}, { 13,  16,  19,  22}, { 12,  15,  18,  21},
    { 12,  14,  17,  20}, { 11,  14,  16,  19}, { 11,  13,  15,  18}, { 10,  12,  15,  17},
    { 10,  12,  14,  16}, {  9,  11,  13,  15}, {  9,  11,  12,  14}, {  8,  10,  12,  14},
    {  8,   9,  11,  13}, {  7,   9,  11,  12}, {  7,   9,  10,  12}, {  7,   8,  10,  11},
    {  6,   8,   9,  11}, {  6,   7,   9,  10}, {  6,   7,   8,   9}, {  2,   2,   2,   2},
};

static const uint8_t h264_trans_lps[64] = {
     0,  0,  1,  2,  2,  4,  4,  5,  6,  7,  8,  9,  9, 11, 11, 12,
    13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22, 23, 24,
    24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33,
    33, 33, 34, 34, 35, 35, 35, 36, 36, 36, 37, 37, 37, 38, 38, 63,
};

/*
 * (m, n) of the contexts used here (Tables 9-12, 9-13, 9-17, 9-18): mb_type of an I slice
 * (3-10), mb_skip_flag and mb_type of a P slice (11-20, one row per cabac_init_idc),
 * mb_qp_delta and intra_chroma_pred_mode (60-67, the same for every slice type), and
 * coded_block_flag of a luma DC block (85-88).
 */
static const int8_t h264_mn_i[][2] = {          /* 3..10 */
    {20, -15}, {2, 54}, {3, 74}, {-28, 127}, {-23, 104}, {-6, 53}, {-1, 54}, {7, 51},
};
static const int8_t h264_mn_p[3][10][2] = {     /* 11..20 */
    {{23, 33}, {23, 2}, {21, 0}, {1, 9}, {0, 49}, {-37, 118}, {5, 57}, {-13, 78}, {-11, 65}, {1, 62}},
    {{22, 25}, {34, 0}, {16, 0}, {-2, 9}, {4, 41}, {-29, 118}, {2, 65}, {-6, 71}, {-13, 79}, {5, 52}},
    {{29, 16}, {25, 0}, {14, 0}, {-10, 51}, {-3, 62}, {-27, 99}, {26, 16}, {-4, 85}, {-24, 102}, {5, 57}},
};
static const int8_t h264_mn_qp_chroma[][2] = {  /* 60..67 */
    {0, 41}, {0, 63}, {0, 63}, {0, 63}, {-9, 83}, {4, 86}, {0, 97}, {-7, 72},
};
static const int8_t h264_mn_cbf_dc[4][4][2] = { /* 85..88: I, then P by cabac_init_idc */
    {{-17, 123}, {-12, 115}, {-16, 122}, {-11, 115}},
    {{-7, 92}, {-5, 89}, {-7, 96}, {-13, 108}},
    {{0, 80}, {-5, 89}, {-7, 94}, {-4, 92}},
    {{11, 80}, {5, 76}, {2, 84}, {5, 78}},
};

/* the residual's contexts of an I slice, 85..275 (Tables 9-18 to 9-23) */
static const int8_t h264_mn_res_i[191][2] = {
    {-17, 123}, {-12, 115}, {-16, 122}, {-11, 115}, {-12, 63}, {-2, 68}, {-15, 84}, {-13, 104},   /* 85 */
    {-3, 70}, {-8, 93}, {-10, 90}, {-30, 127}, {-1, 74}, {-6, 97}, {-7, 91}, {-20, 127},   /* 93 */
    {-4, 56}, {-5, 82}, {-7, 76}, {-22, 125}, {-7, 93}, {-11, 87}, {-3, 77}, {-5, 71},   /* 101 */
    {-4, 63}, {-4, 68}, {-12, 84}, {-7, 62}, {-7, 65}, {8, 61}, {5, 56}, {-2, 66},   /* 109 */
    {1, 64}, {0, 61}, {-2, 78}, {1, 50}, {7, 52}, {10, 35}, {0, 44}, {11, 38},   /* 117 */
    {1, 45}, {0, 46}, {5, 44}, {31, 17}, {1, 51}, {7, 50}, {28, 19}, {16, 33},   /* 125 */
    {14, 62}, {-13, 108}, {-15, 100}, {-13, 101}, {-13, 91}, {-12, 94}, {-10, 88}, {-16, 84},   /* 133 */
    {-10, 86}, {-7, 83}, {-13, 87}, {-19, 94}, {1, 70}, {0, 72}, {-5, 74}, {18, 59},   /* 141 */
    {-8, 102}, {-15, 100}, {0, 95}, {-4, 75}, {2, 72}, {-11, 75}, {-3, 71}, {15, 46},   /* 149 */
    {-13, 69}, {0, 62}, {0, 65}, {21, 37}, {-15, 72}, {9, 57}, {16, 54}, {0, 62},   /* 157 */
    {12, 72}, {24, 0}, {15, 9}, {8, 25}, {13, 18}, {15, 9}, {13, 19}, {10, 37},   /* 165 */
    {12, 18}, {6, 29}, {20, 33}, {15, 30}, {4, 45}, {1, 58}, {0, 62}, {7, 61},   /* 173 */
    {12, 38}, {11, 45}, {15, 39}, {11, 42}, {13, 44}, {16, 45}, {12, 41}, {10, 49},   /* 181 */
    {30, 34}, {18, 42}, {10, 55}, {17, 51}, {17, 46}, {0, 89}, {26, -19}, {22, -17},   /* 189 */
    {26, -17}, {30, -25}, {28, -20}, {33, -23}, {37, -27}, {33, -23}, {40, -28}, {38, -17},   /* 197 */
    {33, -11}, {40, -15}, {41, -6}, {38, 1}, {41, 17}, {30, -6}, {27, 3}, {26, 22},   /* 205 */
    {37, -16}, {35, -4}, {38, -8}, {38, -3}, {37, 3}, {38, 5}, {42, 0}, {35, 16},   /* 213 */
    {39, 22}, {14, 48}, {27, 37}, {21, 60}, {12, 68}, {2, 97}, {-3, 71}, {-6, 42},   /* 221 */
    {-5, 50}, {-3, 54}, {-2, 62}, {0, 58}, {1, 63}, {-2, 72}, {-1, 74}, {-9, 91},   /* 229 */
    {-5, 67}, {-5, 27}, {-3, 39}, {-2, 44}, {0, 46}, {-16, 64}, {-8, 68}, {-10, 78},   /* 237 */
    {-6, 77}, {-10, 86}, {-12, 92}, {-15, 55}, {-10, 60}, {-6, 62}, {-4, 65}, {-12, 73},   /* 245 */
    {-8, 76}, {-7, 80}, {-9, 88}, {-17, 110}, {-11, 97}, {-20, 84}, {-11, 79}, {-6, 73},   /* 253 */
    {-4, 74}, {-13, 86}, {-13, 96}, {-11, 97}, {-19, 117}, {-8, 78}, {-5, 33}, {-4, 48},   /* 261 */
    {-2, 53}, {-3, 62}, {-13, 71}, {-10, 79}, {-12, 86}, {-13, 90}, {-14, 97},   /* 269 */
};

/* 9.3.1.1: the state a context starts in, as preCtxState (1..126) */
static inline int h264_ctx_pre(const int8_t mn[2], int qp)
{
    int pre = ((mn[0] * (qp < 0 ? 0 : qp > 51 ? 51 : qp)) >> 4) + mn[1];

    return pre < 1 ? 1 : pre > 126 ? 126 : pre;
}

/* which cabac_init_idc gives these preCtxStates for contexts 14..20 (-1: none) */
static inline int h264_cabac_idc_of(const uint32_t *pre14, int qp)
{
    int idc, k;

    for (idc = 0; idc < 3; idc++) {
        for (k = 0; k < 7; k++) {
            if ((uint32_t)h264_ctx_pre(h264_mn_p[idc][3 + k], qp) != pre14[k]) {
                break;
            }
        }
        if (k == 7) {
            return idc;
        }
    }
    return -1;
}

typedef struct H264Cabac {
    H264Out *o;
    uint32_t low, range;
    int outstanding;
    bool first;
    uint8_t p[288], mps[288];
} H264Cabac;

static inline void h264_cabac_set(H264Cabac *c, int ctx, const int8_t mn[2], int qp)
{
    int pre = h264_ctx_pre(mn, qp);

    c->p[ctx] = pre <= 63 ? 63 - pre : pre - 64;
    c->mps[ctx] = pre > 63;
}

static inline void h264_cabac_engine(H264Cabac *c)
{
    c->low = 0;
    c->range = 510;
    c->outstanding = 0;
    c->first = true;
}

static inline void h264_cabac_init(H264Cabac *c, H264Out *o, bool idr, int qp, int idc)
{
    int k;

    memset(c, 0, sizeof(*c));
    c->o = o;
    for (k = 0; k < 8; k++) {
        h264_cabac_set(c, 3 + k, h264_mn_i[k], qp);
        h264_cabac_set(c, 60 + k, h264_mn_qp_chroma[k], qp);
    }
    for (k = 0; k < 10; k++) {
        h264_cabac_set(c, 11 + k, h264_mn_p[idc < 0 || idc > 2 ? 0 : idc][k], qp);
    }
    for (k = 0; k < 4; k++) {
        h264_cabac_set(c, 85 + k, h264_mn_cbf_dc[idr ? 0 : 1 + (idc < 0 || idc > 2 ? 0 : idc)][k], qp);
    }
    if (idr) {
        for (k = 0; k < 191; k++) {
            h264_cabac_set(c, 85 + k, h264_mn_res_i[k], qp);
        }
    }
    h264_cabac_engine(c);
}

static inline void h264_cabac_put(H264Cabac *c, int b)
{
    if (c->first) {
        c->first = false;
    } else {
        h264_bits(c->o, b, 1);
    }
    for (; c->outstanding > 0; c->outstanding--) {
        h264_bits(c->o, 1 - b, 1);
    }
}

static inline void h264_cabac_renorm(H264Cabac *c)
{
    while (c->range < 256) {
        if (c->low < 256) {
            h264_cabac_put(c, 0);
        } else if (c->low >= 512) {
            c->low -= 512;
            h264_cabac_put(c, 1);
        } else {
            c->low -= 256;
            c->outstanding++;
        }
        c->range <<= 1;
        c->low <<= 1;
    }
}

static inline void h264_cabac_bin(H264Cabac *c, int ctx, int bin)
{
    uint32_t lps = h264_range_lps[c->p[ctx]][(c->range >> 6) & 3];

    c->range -= lps;
    if (bin != c->mps[ctx]) {
        c->low += c->range;
        c->range = lps;
        if (c->p[ctx] == 0) {
            c->mps[ctx] = 1 - c->mps[ctx];
        }
        c->p[ctx] = h264_trans_lps[c->p[ctx]];
    } else if (c->p[ctx] < 62) {
        c->p[ctx]++;
    }
    h264_cabac_renorm(c);
}

/* 9.3.4.5: a bin before termination; a 1 flushes, its last bit being the stop bit */
static inline void h264_cabac_terminate(H264Cabac *c, int bin)
{
    c->range -= 2;
    if (!bin) {
        h264_cabac_renorm(c);
        return;
    }
    c->low += c->range;
    c->range = 2;
    h264_cabac_renorm(c);
    h264_cabac_put(c, (c->low >> 9) & 1);
    h264_bits(c->o, ((c->low >> 7) & 3) | 1, 2);
}

/* 9.3.4.4 */
static inline void h264_cabac_bypass(H264Cabac *c, int bin)
{
    c->low <<= 1;
    if (bin) {
        c->low += c->range;
    }
    if (c->low >= 1024) {
        h264_cabac_put(c, 1);
        c->low -= 1024;
    } else if (c->low < 512) {
        h264_cabac_put(c, 0);
    } else {
        c->low -= 512;
        c->outstanding++;
    }
}

/* ---- Intra 16x16 with its residual (CABAC, an IDR picture) ---- */

static const uint8_t h264_zigzag4[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
static const uint16_t h264_mf[6][3] = {
    {13107, 5243, 8066}, {11916, 4660, 7490}, {10082, 4194, 6554},
    {9362, 3647, 5825}, {8192, 3355, 5243}, {7282, 2893, 4559},
};
static const uint8_t h264_v[6][3] = { {10, 16, 13}, {11, 18, 14}, {13, 20, 16}, {14, 23, 18}, {16, 25, 20}, {18, 29, 23} };
static const uint8_t h264_qpc[22] = { 29, 30, 31, 32, 32, 33, 34, 34, 35, 35, 36, 36, 37, 37, 37, 38, 38, 38, 39, 39, 39, 39 };

static inline int h264_cls(int pos)                 /* raster position in a 4x4 block: a, b or c */
{
    int x = pos & 3, y = pos >> 2;

    return !(x & 1) && !(y & 1) ? 0 : (x & 1) && (y & 1) ? 1 : 2;
}

static inline int h264_chroma_qp(int qp)
{
    return qp < 30 ? qp : h264_qpc[(qp > 51 ? 51 : qp) - 30];
}

static inline int h264_quant(int w, int mf, int bias, int bits)
{
    int a = w < 0 ? -w : w;

    a = (int)(((int64_t)a * mf + bias) >> bits);
    return w < 0 ? -a : a;
}

static inline void h264_fdct4(const int *in, int *out)  /* rows, then columns */
{
    int t[16], i;

    for (i = 0; i < 4; i++) {
        const int *x = in + 4 * i;
        int a0 = x[0] + x[3], a1 = x[1] + x[2], a2 = x[1] - x[2], a3 = x[0] - x[3];

        t[4 * i] = a0 + a1;
        t[4 * i + 1] = 2 * a3 + a2;
        t[4 * i + 2] = a0 - a1;
        t[4 * i + 3] = a3 - 2 * a2;
    }
    for (i = 0; i < 4; i++) {
        int a0 = t[i] + t[12 + i], a1 = t[4 + i] + t[8 + i], a2 = t[4 + i] - t[8 + i], a3 = t[i] - t[12 + i];

        out[i] = a0 + a1;
        out[4 + i] = 2 * a3 + a2;
        out[8 + i] = a0 - a1;
        out[12 + i] = a3 - 2 * a2;
    }
}

/* 8.5.12.2: the residual of a 4x4 block from its scaled coefficients (rows, then columns) */
static inline void h264_idct4(const int *d, int *r)
{
    int t[16], i;

    for (i = 0; i < 4; i++) {
        const int *x = d + 4 * i;
        int e0 = x[0] + x[2], e1 = x[0] - x[2], e2 = (x[1] >> 1) - x[3], e3 = x[1] + (x[3] >> 1);

        t[4 * i] = e0 + e3;
        t[4 * i + 1] = e1 + e2;
        t[4 * i + 2] = e1 - e2;
        t[4 * i + 3] = e0 - e3;
    }
    for (i = 0; i < 4; i++) {
        int e0 = t[i] + t[8 + i], e1 = t[i] - t[8 + i], e2 = (t[4 + i] >> 1) - t[12 + i], e3 = t[4 + i] + (t[12 + i] >> 1);

        r[i] = (e0 + e3 + 32) >> 6;
        r[4 + i] = (e1 + e2 + 32) >> 6;
        r[8 + i] = (e1 - e2 + 32) >> 6;
        r[12 + i] = (e0 - e3 + 32) >> 6;
    }
}

/* 8.5.12.1: an AC coefficient scaled; the DC comes from the DC transform */
static inline int h264_scale_ac(int c, int qp, int pos)
{
    int ls = 16 * h264_v[qp % 6][h264_cls(pos)];

    return qp >= 24 ? (c * ls) << (qp / 6 - 4) : (c * ls + (1 << (3 - qp / 6))) >> (4 - qp / 6);
}

static inline uint8_t h264_clip1(int x)
{
    return x < 0 ? 0 : x > 255 ? 255 : x;
}

/* the IDR picture being coded: its reconstruction (before deblocking) and what each macroblock has */
typedef struct H264Pic {
    int mbw, mbh;
    uint8_t *y, *u, *v;
    uint8_t *kind;
    uint32_t *cbf;              /* 0-15 luma AC by raster 4x4, 16 luma DC, 17-18 Cb/Cr DC, 19-22 Cb AC, 23-26 Cr AC */
    uint8_t (*nnz)[24];         /* CAVLC: total_coeff of 0-15 luma AC (raster 4x4), 16-19 Cb AC, 20-23 Cr AC */
} H264Pic;

/* condTermFlagN of coded_block_flag (9.3.3.1.1.9) for a neighbouring macroblock's block */
static inline int h264_cbf_cond(const H264Pic *p, int mx, int my, int bit, bool needs_cbp)
{
    unsigned mb;

    if (mx < 0 || my < 0) {
        return 1;                                   /* not available, and this one is intra */
    }
    mb = my * p->mbw + mx;
    if (p->kind[mb] == H264_PCM) {
        return 1;
    }
    if (p->kind[mb] == H264_PRED && needs_cbp) {
        return 0;                                   /* no such block coded there */
    }
    return (p->cbf[mb] >> bit) & 1;
}

static inline void h264_cabac_block(H264Cabac *c, int cat, const int *coef, int n, int cond)
{
    static const uint8_t cbf_off[5] = { 0, 4, 8, 12, 16 }, sig_off[5] = { 0, 15, 29, 44, 47 }, abs_off[5] = { 0, 10, 20, 30, 39 };
    int last = -1, i, eq1 = 0, gt1 = 0;

    for (i = 0; i < n; i++) {
        if (coef[i]) {
            last = i;
        }
    }
    h264_cabac_bin(c, 85 + cbf_off[cat] + cond, last >= 0);
    if (last < 0) {
        return;
    }
    for (i = 0; i < n - 1; i++) {
        int inc = cat == 3 ? (i < 2 ? i : 2) : i;

        h264_cabac_bin(c, 105 + sig_off[cat] + inc, coef[i] != 0);
        if (coef[i]) {
            h264_cabac_bin(c, 166 + sig_off[cat] + inc, i == last);
            if (i == last) {
                break;
            }
        }
    }
    for (i = last; i >= 0; i--) {
        int a, k;

        if (!coef[i]) {
            continue;
        }
        a = (coef[i] < 0 ? -coef[i] : coef[i]) - 1;
        h264_cabac_bin(c, 227 + abs_off[cat] + (gt1 ? 0 : (1 + eq1 < 4 ? 1 + eq1 : 4)), a > 0);
        if (a > 0) {
            int ctx = 227 + abs_off[cat] + 5 + (gt1 < 4 - (cat == 3) ? gt1 : 4 - (cat == 3));

            for (k = 1; k < 14; k++) {
                h264_cabac_bin(c, ctx, k < a);
                if (k >= a) {
                    break;
                }
            }
            if (a >= 14) {                          /* the suffix: Exp-Golomb, k = 0 */
                unsigned x = a - 14;
                int bits = 0;

                while (x >= (1u << bits)) {
                    h264_cabac_bypass(c, 1);
                    x -= 1u << bits;
                    bits++;
                }
                h264_cabac_bypass(c, 0);
                while (bits--) {
                    h264_cabac_bypass(c, (x >> bits) & 1);
                }
            }
            gt1++;
        } else {
            eq1++;
        }
        h264_cabac_bypass(c, coef[i] < 0);
    }
}

/* Intra 16x16 DC prediction of luma (8.3.3.3) from the picture's reconstruction */
static inline int h264_pred_luma(const H264Pic *p, int mx, int my)
{
    int w = p->mbw * 16, sum = 0, i;

    if (mx && my) {
        for (i = 0; i < 16; i++) {
            sum += p->y[(my * 16 - 1) * w + mx * 16 + i] + p->y[(my * 16 + i) * w + mx * 16 - 1];
        }
        return (sum + 16) >> 5;
    }
    if (mx || my) {
        for (i = 0; i < 16; i++) {
            sum += my ? p->y[(my * 16 - 1) * w + mx * 16 + i] : p->y[(my * 16 + i) * w + mx * 16 - 1];
        }
        return (sum + 8) >> 4;
    }
    return 128;
}

/* chroma DC prediction of one 4x4 block (8.3.4.1-3: each block's own rule) */
static inline int h264_pred_chroma(const uint8_t *pl, int cw, int mx, int my, int bx, int by)
{
    int x0 = mx * 8 + bx * 4, y0 = my * 8 + by * 4, st = 0, sl = 0, i;
    bool top = my > 0, left = mx > 0;

    for (i = 0; i < 4; i++) {
        st += top ? pl[(y0 - by * 4 - 1) * cw + x0 + i] : 0;
        sl += left ? pl[(y0 + i) * cw + x0 - bx * 4 - 1] : 0;
    }
    if ((bx == 0 && by == 0) || (bx == 1 && by == 1)) {
        return top && left ? (st + sl + 4) >> 3 : left ? (sl + 2) >> 2 : top ? (st + 2) >> 2 : 128;
    }
    if (bx == 1) {                                  /* the top right block: the top first */
        return top ? (st + 2) >> 2 : left ? (sl + 2) >> 2 : 128;
    }
    return left ? (sl + 2) >> 2 : top ? (st + 2) >> 2 : 128;   /* bottom left: the left first */
}

/* One Intra 16x16 macroblock's levels (DC prediction everywhere), and what the decoder makes of them */
typedef struct H264MbLev {
    int dcq[16];                /* luma DC levels, the 4x4 DC matrix in raster order */
    int lev[16][16];            /* luma AC levels: by 4x4 block in raster order, by raster position (0 unused) */
    int cdc[2][4];              /* Cb, Cr DC levels (2x2, raster) */
    int clev[2][4][16];         /* Cb, Cr AC levels */
    int cbp_luma, cbp_chroma;   /* 0 or 15; 0, 1 (DC only) or 2: what is not zero */
} H264MbLev;

#define H264_LEVEL_MAX  2000    /* (CAVLC's escape reaches about 2063 at the start of a block) */

static inline int h264_quant_c(int w, int mf, int bias, int bits)
{
    int l = h264_quant(w, mf, bias, bits);

    return l > H264_LEVEL_MAX ? H264_LEVEL_MAX : l < -H264_LEVEL_MAX ? -H264_LEVEL_MAX : l;
}

/*
 * The residual of one macroblock (or none where `plain` says so: prediction alone),
 * transformed and quantised, and its reconstruction into the picture (8.5.10-8.5.12).
 */
static inline void h264_intra_levels(H264Pic *p, const H264Src *s, int mx, int my, int qp, bool plain, H264MbLev *L)
{
    static const int8_t hd[4][4] = { {1, 1, 1, 1}, {1, 1, -1, -1}, {1, -1, -1, 1}, {1, -1, 1, -1} };
    unsigned mb = my * p->mbw + mx;
    int w = p->mbw * 16, cw = w / 2, qpc = h264_chroma_qp(qp);
    int qbits = 15 + qp / 6, qbitsc = 15 + qpc / 6;
    int pred = h264_pred_luma(p, mx, my);
    int coef[16][16], dc[16], i, j, b, any;

    memset(L, 0, sizeof(*L));
    p->kind[mb] = plain ? H264_PRED : H264_INTRA;

    /* luma: residual, transform, quantisation; b is the 4x4 block in raster order */
    for (b = 0; b < 16; b++) {
        int bx = b & 3, by = b >> 2, res[16];

        for (j = 0; j < 4; j++) {
            for (i = 0; i < 4; i++) {
                res[j * 4 + i] = s->y[(my * 16 + by * 4 + j) * s->ystride + mx * 16 + bx * 4 + i] - pred;
            }
        }
        h264_fdct4(res, coef[b]);
        dc[b] = coef[b][0];
        if (!plain) {
            for (i = 1; i < 16; i++) {
                L->lev[b][i] = h264_quant_c(coef[b][i], h264_mf[qp % 6][h264_cls(i)], (1 << qbits) / 3, qbits);
            }
        }
    }
    {
        int t[16], hdc[16];

        for (j = 0; j < 4; j++) {                   /* Hadamard of the DCs, halved */
            for (i = 0; i < 4; i++) {
                int sum = 0, k;

                for (k = 0; k < 4; k++) {
                    sum += hd[j][k] * dc[k * 4 + i];
                }
                t[j * 4 + i] = sum;
            }
        }
        for (j = 0; j < 4; j++) {
            for (i = 0; i < 4; i++) {
                int sum = 0, k;

                for (k = 0; k < 4; k++) {
                    sum += t[j * 4 + k] * hd[k][i];
                }
                hdc[j * 4 + i] = sum >= 0 ? (sum + 1) >> 1 : -((-sum + 1) >> 1);
            }
        }
        for (i = 0; i < 16; i++) {
            L->dcq[i] = plain ? 0 : h264_quant_c(hdc[i], h264_mf[qp % 6][0], (2 << qbits) / 3, qbits + 1);
        }
    }
    for (any = 0, b = 0; b < 16; b++) {
        for (i = 1; i < 16; i++) {
            any |= L->lev[b][i];
        }
    }
    L->cbp_luma = any ? 15 : 0;

    /* luma reconstruction (8.5.10, 8.5.12) */
    {
        int t[16], dcy[16];

        for (j = 0; j < 4; j++) {
            for (i = 0; i < 4; i++) {
                int sum = 0, k;

                for (k = 0; k < 4; k++) {
                    sum += hd[j][k] * L->dcq[k * 4 + i];
                }
                t[j * 4 + i] = sum;
            }
        }
        for (j = 0; j < 4; j++) {
            for (i = 0; i < 4; i++) {
                int sum = 0, k, ls = 16 * h264_v[qp % 6][0];

                for (k = 0; k < 4; k++) {
                    sum += t[j * 4 + k] * hd[k][i];
                }
                dcy[j * 4 + i] = qp >= 36 ? (sum * ls) << (qp / 6 - 6) : (sum * ls + (1 << (5 - qp / 6))) >> (6 - qp / 6);
            }
        }
        for (b = 0; b < 16; b++) {
            int bx = b & 3, by = b >> 2, d[16], r[16];

            d[0] = dcy[b];
            for (i = 1; i < 16; i++) {
                d[i] = h264_scale_ac(L->lev[b][i], qp, i);
            }
            h264_idct4(d, r);
            for (j = 0; j < 4; j++) {
                for (i = 0; i < 4; i++) {
                    p->y[(my * 16 + by * 4 + j) * w + mx * 16 + bx * 4 + i] = h264_clip1(pred + r[j * 4 + i]);
                }
            }
        }
    }
    /* chroma: Cb then Cr, each its DC (2x2) and its four AC blocks */
    {
        int cpred[2][4], comp, anydc = 0, anyac = 0;

        for (comp = 0; comp < 2; comp++) {
            const uint8_t *src = comp ? s->v : s->u;
            uint8_t *pl = comp ? p->v : p->u;
            int cd[4];

            for (b = 0; b < 4; b++) {
                int bx = b & 1, by = b >> 1, res[16], cf[16];

                cpred[comp][b] = h264_pred_chroma(pl, cw, mx, my, bx, by);
                for (j = 0; j < 4; j++) {
                    for (i = 0; i < 4; i++) {
                        res[j * 4 + i] = h264_src_c(s, src, mx * 8 + bx * 4 + i, my * 8 + by * 4 + j) - cpred[comp][b];
                    }
                }
                h264_fdct4(res, cf);
                cd[b] = cf[0];
                if (!plain) {
                    for (i = 1; i < 16; i++) {
                        L->clev[comp][b][i] = h264_quant_c(cf[i], h264_mf[qpc % 6][h264_cls(i)], (1 << qbitsc) / 3, qbitsc);
                        anyac |= L->clev[comp][b][i];
                    }
                }
            }
            {
                int hh[4] = { cd[0] + cd[1] + cd[2] + cd[3], cd[0] - cd[1] + cd[2] - cd[3],
                              cd[0] + cd[1] - cd[2] - cd[3], cd[0] - cd[1] - cd[2] + cd[3] };

                for (i = 0; i < 4; i++) {
                    L->cdc[comp][i] = plain ? 0 : h264_quant_c(hh[i], h264_mf[qpc % 6][0], (2 << qbitsc) / 3, qbitsc + 1);
                    anydc |= L->cdc[comp][i];
                }
            }
        }
        L->cbp_chroma = anyac ? 2 : anydc ? 1 : 0;
        /* chroma reconstruction (8.5.11) */
        for (comp = 0; comp < 2; comp++) {
            uint8_t *pl = comp ? p->v : p->u;
            int *q = L->cdc[comp], ls = 16 * h264_v[qpc % 6][0];
            int ff[4] = { q[0] + q[1] + q[2] + q[3], q[0] - q[1] + q[2] - q[3],
                          q[0] + q[1] - q[2] - q[3], q[0] - q[1] - q[2] + q[3] };

            for (b = 0; b < 4; b++) {
                int bx = b & 1, by = b >> 1, d[16], r[16];

                d[0] = ((ff[b] * ls) << (qpc / 6)) >> 5;
                for (i = 1; i < 16; i++) {
                    d[i] = h264_scale_ac(L->clev[comp][b][i], qpc, i);
                }
                h264_idct4(d, r);
                for (j = 0; j < 4; j++) {
                    for (i = 0; i < 4; i++) {
                        pl[(my * 8 + by * 4 + j) * cw + mx * 8 + bx * 4 + i] = h264_clip1(cpred[comp][b] + r[j * 4 + i]);
                    }
                }
            }
        }
    }
}

/*
 * One macroblock as I_16x16_2_2_1 (DC prediction, every luma and chroma block with its
 * residual), or with no residual at all where `plain` says so (I_16x16_2_0_0): the bins from
 * mb_type on, and its reconstruction into the picture.
 */
static inline void h264_cabac_intra_mb(H264Cabac *c, H264Pic *p, const H264Src *s, int mx, int my, int qp, bool plain)
{
    unsigned mb = my * p->mbw + mx;
    H264MbLev L;
    int i, b;
    uint32_t cbf = 0;
    bool a = mx > 0, bt = my > 0;

    h264_cabac_bin(c, 3 + a + bt, 1);               /* not I_NxN */
    h264_cabac_terminate(c, 0);                     /* not I_PCM */
    h264_cabac_bin(c, 3 + 3, !plain);               /* luma AC: all blocks, or none */
    h264_cabac_bin(c, 3 + 4, !plain);               /* chroma: DC and AC, or none */
    if (!plain) {
        h264_cabac_bin(c, 3 + 5, 1);
        h264_cabac_bin(c, 3 + 6, 1);                /* prediction mode 2: DC */
        h264_cabac_bin(c, 3 + 7, 0);
    } else {
        h264_cabac_bin(c, 3 + 6, 1);
        h264_cabac_bin(c, 3 + 7, 0);
    }
    h264_cabac_bin(c, 64, 0);                       /* intra_chroma_pred_mode: DC */
    h264_cabac_bin(c, 60, 0);                       /* mb_qp_delta: 0 */
    h264_intra_levels(p, s, mx, my, qp, plain, &L);

    /* the luma bins: DC, then the AC blocks in luma4x4BlkIdx order */
    {
        int list[16];

        for (i = 0; i < 16; i++) {
            list[i] = L.dcq[h264_zigzag4[i]];
        }
        h264_cabac_block(c, 0, list, 16, h264_cbf_cond(p, mx - 1, my, 16, false) + 2 * h264_cbf_cond(p, mx, my - 1, 16, false));
        for (i = 0; i < 16; i++) {
            cbf |= (uint32_t)(list[i] != 0) << 16;
        }
    }
    if (!plain) {
        int blk, comp;

        for (blk = 0; blk < 16; blk++) {
            int b8 = blk >> 2, sub = blk & 3;
            int bx = (b8 & 1) * 2 + (sub & 1), by = (b8 >> 1) * 2 + (sub >> 1), rb = by * 4 + bx;
            int list[15], ca, cb, nz = 0;

            for (i = 0; i < 15; i++) {
                list[i] = L.lev[rb][h264_zigzag4[i + 1]];
                nz |= list[i];
            }
            ca = bx ? (cbf >> (rb - 1)) & 1 : h264_cbf_cond(p, mx - 1, my, by * 4 + 3, true);
            cb = by ? (cbf >> (rb - 4)) & 1 : h264_cbf_cond(p, mx, my - 1, 12 + bx, true);
            h264_cabac_block(c, 1, list, 15, ca + 2 * cb);
            cbf |= (uint32_t)(nz != 0) << rb;
        }
        for (comp = 0; comp < 2; comp++) {
            int bit = 17 + comp, nz = L.cdc[comp][0] | L.cdc[comp][1] | L.cdc[comp][2] | L.cdc[comp][3];

            h264_cabac_block(c, 3, L.cdc[comp], 4, h264_cbf_cond(p, mx - 1, my, bit, true) + 2 * h264_cbf_cond(p, mx, my - 1, bit, true));
            cbf |= (uint32_t)(nz != 0) << bit;
        }
        for (comp = 0; comp < 2; comp++) {
            int base = 19 + 4 * comp;

            for (b = 0; b < 4; b++) {
                int bx = b & 1, by = b >> 1, list[15], nz = 0, ca, cb;

                for (i = 0; i < 15; i++) {
                    list[i] = L.clev[comp][b][h264_zigzag4[i + 1]];
                    nz |= list[i];
                }
                ca = bx ? (cbf >> (base + b - 1)) & 1 : h264_cbf_cond(p, mx - 1, my, base + by * 2 + 1, true);
                cb = by ? (cbf >> (base + b - 2)) & 1 : h264_cbf_cond(p, mx, my - 1, base + 2 + bx, true);
                h264_cabac_block(c, 4, list, 15, ca + 2 * cb);
                cbf |= (uint32_t)(nz != 0) << (base + b);
            }
        }
    }
    p->cbf[mb] = cbf;
}

/*
 * The slice data after a CABAC slice header (which ends byte-aligned with its
 * cabac_alignment_one_bits), up to and with its trailing bits.  An IDR picture is Intra 16x16
 * with its residual for as long as `budget` (bytes of the whole output) lasts, then predicted
 * only; a P picture follows kinds[] (raw samples or skipped).  kinds[] says afterwards what
 * each macroblock became.
 */
static inline void h264_cabac_slice_data(H264Out *o, const H264Src *s, int mbw, int mbh, bool idr,
                                         int qp, int idc, uint8_t *kinds, size_t budget)
{
    unsigned n = mbw * mbh, mb;
    H264Pic pic = { .mbw = mbw, .mbh = mbh };
    H264Cabac c;

    if (idr) {
        size_t luma = (size_t)n * 256;

        pic.y = calloc(luma * 3 / 2, 1);
        pic.u = pic.y + luma;
        pic.v = pic.u + luma / 4;
        pic.kind = kinds;
        pic.cbf = calloc(n, sizeof(uint32_t));
    }
    h264_cabac_init(&c, o, idr, qp, idc);
    for (mb = 0; mb < n; mb++) {
        int mx = mb % mbw, my = mb / mbw, k = kinds[mb];
        bool a = mx > 0, b = my > 0;

        if (idr) {
            /* the worst a macroblock costs here is about 1.5 kB (QP 10); the rest are predicted */
            h264_cabac_intra_mb(&c, &pic, s, mx, my, qp, o->len + 2048 + (n - mb) * 2 > budget);
            h264_cabac_terminate(&c, mb == n - 1);      /* end_of_slice_flag */
            continue;
        }
        h264_cabac_bin(&c, 11 + (a && kinds[mb - 1] != H264_SKIP) + (b && kinds[mb - mbw] != H264_SKIP), k == H264_SKIP);
        if (k == H264_PCM) {
            h264_cabac_bin(&c, 14, 1);                  /* prefix: intra */
            h264_cabac_bin(&c, 17, 1);                  /* not I_NxN */
            h264_cabac_terminate(&c, 1);                /* I_PCM */
            h264_align_zero(o);
            h264_pcm_samples(o, s, mx, my);
            h264_cabac_engine(&c);
        }
        h264_cabac_terminate(&c, mb == n - 1);          /* end_of_slice_flag */
    }
    h264_align_zero(o);                                 /* the flush wrote the stop bit */
    if (idr) {
        free(pic.y);
        free(pic.cbf);
    }
}

/* ---- CAVLC: the residual (7.3.5.3.2, 9.2) and a Baseline stream's slice data ---- */

/* coeff_token (Table 9-5), by TotalCoeff * 4 + TrailingOnes: 0 <= nC < 2, 2 <= nC < 4, 4 <= nC < 8, 8 <= nC */
static const uint8_t h264_ct_len[4][68] = {
    { 1, 0, 0, 0, 6, 2, 0, 0, 8, 6, 3, 0, 9, 8, 7, 5, 10, 9, 8, 6, 11, 10, 9, 7, 13, 11, 10, 8, 13, 13, 11, 9,
      13, 13, 13, 10, 14, 14, 13, 11, 14, 14, 14, 13, 15, 15, 14, 14, 15, 15, 15, 14, 16, 15, 15, 15,
      16, 16, 16, 15, 16, 16, 16, 16, 16, 16, 16, 16 },
    { 2, 0, 0, 0, 6, 2, 0, 0, 6, 5, 3, 0, 7, 6, 6, 4, 8, 6, 6, 4, 8, 7, 7, 5, 9, 8, 8, 6, 11, 9, 9, 6,
      11, 11, 11, 7, 12, 11, 11, 9, 12, 12, 12, 11, 12, 12, 12, 11, 13, 13, 13, 12, 13, 13, 13, 13,
      13, 14, 13, 13, 14, 14, 14, 13, 14, 14, 14, 14 },
    { 4, 0, 0, 0, 6, 4, 0, 0, 6, 5, 4, 0, 6, 5, 5, 4, 7, 5, 5, 4, 7, 5, 5, 4, 7, 6, 6, 4, 7, 6, 6, 4,
      8, 7, 7, 5, 8, 8, 7, 6, 9, 8, 8, 7, 9, 9, 8, 8, 9, 9, 9, 8, 10, 9, 9, 9,
      10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10 },
    { 6, 0, 0, 0, 6, 6, 0, 0, 6, 6, 6, 0, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
      6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
      6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6 },
};
static const uint8_t h264_ct_bits[4][68] = {
    { 1, 0, 0, 0, 5, 1, 0, 0, 7, 4, 1, 0, 7, 6, 5, 3, 7, 6, 5, 3, 7, 6, 5, 4, 15, 6, 5, 4, 11, 14, 5, 4,
      8, 10, 13, 4, 15, 14, 9, 4, 11, 10, 13, 12, 15, 14, 9, 12, 11, 10, 13, 8, 15, 1, 9, 12,
      11, 14, 13, 8, 7, 10, 9, 12, 4, 6, 5, 8 },
    { 3, 0, 0, 0, 11, 2, 0, 0, 7, 7, 3, 0, 7, 10, 9, 5, 7, 6, 5, 4, 4, 6, 5, 6, 7, 6, 5, 8, 15, 6, 5, 4,
      11, 14, 13, 4, 15, 10, 9, 4, 11, 14, 13, 12, 8, 10, 9, 8, 15, 14, 13, 12, 11, 10, 9, 12,
      7, 11, 6, 8, 9, 8, 10, 1, 7, 6, 5, 4 },
    { 15, 0, 0, 0, 15, 14, 0, 0, 11, 15, 13, 0, 8, 12, 14, 12, 15, 10, 11, 11, 11, 8, 9, 10, 9, 14, 13, 9, 8, 10, 9, 8,
      15, 14, 13, 13, 11, 14, 10, 12, 15, 10, 13, 12, 11, 14, 9, 12, 8, 10, 13, 8, 13, 7, 9, 12,
      9, 12, 11, 10, 5, 8, 7, 6, 1, 4, 3, 2 },
    { 3, 0, 0, 0, 0, 1, 0, 0, 4, 5, 6, 0, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27,
      28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51,
      52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63 },
};
/* nC = -1 (chroma DC, 4:2:0) */
static const uint8_t h264_cdc_ct_len[20] = { 2, 0, 0, 0, 6, 1, 0, 0, 6, 6, 3, 0, 6, 7, 7, 6, 6, 8, 8, 7 };
static const uint8_t h264_cdc_ct_bits[20] = { 1, 0, 0, 0, 7, 1, 0, 0, 4, 6, 1, 0, 3, 3, 2, 5, 2, 3, 2, 0 };
/* total_zeros (Tables 9-7, 9-8) by TotalCoeff - 1, and for chroma DC (Table 9-9 a) */
static const uint8_t h264_tz_len[15][16] = {
    { 1, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 9 }, { 3, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 6, 6, 6, 6 },
    { 4, 3, 3, 3, 4, 4, 3, 3, 4, 5, 5, 6, 5, 6 }, { 5, 3, 4, 4, 3, 3, 3, 4, 3, 4, 5, 5, 5 },
    { 4, 4, 4, 3, 3, 3, 3, 3, 4, 5, 4, 5 }, { 6, 5, 3, 3, 3, 3, 3, 3, 4, 3, 6 }, { 6, 5, 3, 3, 3, 2, 3, 4, 3, 6 },
    { 6, 4, 5, 3, 2, 2, 3, 3, 6 }, { 6, 6, 4, 2, 2, 3, 2, 5 }, { 5, 5, 3, 2, 2, 2, 4 }, { 4, 4, 3, 3, 1, 3 },
    { 4, 4, 2, 1, 3 }, { 3, 3, 1, 2 }, { 2, 2, 1 }, { 1, 1 },
};
static const uint8_t h264_tz_bits[15][16] = {
    { 1, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 1 }, { 7, 6, 5, 4, 3, 5, 4, 3, 2, 3, 2, 3, 2, 1, 0 },
    { 5, 7, 6, 5, 4, 3, 4, 3, 2, 3, 2, 1, 1, 0 }, { 3, 7, 5, 4, 6, 5, 4, 3, 3, 2, 2, 1, 0 },
    { 5, 4, 3, 7, 6, 5, 4, 3, 2, 1, 1, 0 }, { 1, 1, 7, 6, 5, 4, 3, 2, 1, 1, 0 }, { 1, 1, 5, 4, 3, 3, 2, 1, 1, 0 },
    { 1, 1, 1, 3, 3, 2, 2, 1, 0 }, { 1, 0, 1, 3, 2, 1, 1, 1 }, { 1, 0, 1, 3, 2, 1, 1 }, { 0, 1, 1, 2, 1, 3 },
    { 0, 1, 1, 1, 1 }, { 0, 1, 1, 1 }, { 0, 1, 1 }, { 0, 1 },
};
static const uint8_t h264_cdc_tz_len[3][4] = { { 1, 2, 3, 3 }, { 1, 2, 2 }, { 1, 1 } };
static const uint8_t h264_cdc_tz_bits[3][4] = { { 1, 1, 1, 0 }, { 1, 1, 0 }, { 1, 0 } };
/* run_before (Table 9-10) by min(zerosLeft, 7) - 1 */
static const uint8_t h264_run_len[7][15] = {
    { 1, 1 }, { 1, 2, 2 }, { 2, 2, 2, 2 }, { 2, 2, 2, 3, 3 }, { 2, 2, 3, 3, 3, 3 }, { 2, 3, 3, 3, 3, 3, 3 },
    { 3, 3, 3, 3, 3, 3, 3, 4, 5, 6, 7, 8, 9, 10, 11 },
};
static const uint8_t h264_run_bits[7][15] = {
    { 1, 0 }, { 1, 1, 0 }, { 3, 2, 1, 0 }, { 3, 2, 1, 1, 0 }, { 3, 2, 3, 2, 1, 0 }, { 3, 0, 1, 3, 2, 5, 4 },
    { 7, 6, 5, 4, 3, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
};

/* residual_block_cavlc: n coefficients in scan order, nC (-1: chroma DC); its TotalCoeff */
static inline int h264_cavlc_block(H264Out *o, const int *coef, int n, int nc)
{
    int lev[16], run[16], total = 0, t1 = 0, tz = 0, suffix, k, i;

    for (i = n - 1; i >= 0; i--) {                  /* from the highest frequency down */
        if (!coef[i]) {
            if (total) {
                run[total - 1]++;
            }
            continue;
        }
        lev[total] = coef[i];
        run[total] = 0;
        total++;
    }
    while (t1 < total && t1 < 3 && (lev[t1] == 1 || lev[t1] == -1)) {
        t1++;
    }
    if (nc < 0) {
        h264_bits(o, h264_cdc_ct_bits[total * 4 + t1], h264_cdc_ct_len[total * 4 + t1]);
    } else {
        int t = nc < 2 ? 0 : nc < 4 ? 1 : nc < 8 ? 2 : 3;

        h264_bits(o, h264_ct_bits[t][total * 4 + t1], h264_ct_len[t][total * 4 + t1]);
    }
    if (!total) {
        return 0;
    }
    for (k = 0; k < t1; k++) {
        h264_bits(o, lev[k] < 0, 1);                /* trailing_ones_sign_flag */
    }
    suffix = total > 10 && t1 < 3;
    for (k = t1; k < total; k++) {
        int l = lev[k], code = l > 0 ? 2 * l - 2 : -2 * l - 1, a = l < 0 ? -l : l;

        if (k == t1 && t1 < 3) {
            code -= 2;
        }
        if (suffix == 0 && code < 14) {
            h264_bits(o, 1, code + 1);              /* level_prefix alone */
        } else if (suffix == 0 && code < 30) {
            h264_bits(o, 1, 15);
            h264_bits(o, code - 14, 4);
        } else if (suffix == 0) {
            h264_bits(o, 1, 16);
            h264_bits(o, code - 30, 12);
        } else if (code < (15 << suffix)) {
            h264_bits(o, 1, (code >> suffix) + 1);
            h264_bits(o, code & ((1 << suffix) - 1), suffix);
        } else {
            h264_bits(o, 1, 16);
            h264_bits(o, code - (15 << suffix), 12);
        }
        if (suffix == 0) {
            suffix = 1;
        }
        if (a > (3 << (suffix - 1)) && suffix < 6) {
            suffix++;
        }
    }
    for (k = 0; k < total; k++) {
        tz += run[k];
    }
    if (total < n) {
        if (nc < 0) {
            h264_bits(o, h264_cdc_tz_bits[total - 1][tz], h264_cdc_tz_len[total - 1][tz]);
        } else {
            h264_bits(o, h264_tz_bits[total - 1][tz], h264_tz_len[total - 1][tz]);
        }
    }
    for (k = 0; k < total - 1 && tz > 0; k++) {
        int t = (tz < 7 ? tz : 7) - 1;

        h264_bits(o, h264_run_bits[t][run[k]], h264_run_len[t][run[k]]);
        tz -= run[k];
    }
    return total;
}

/* nN of 9.2.1: the TotalCoeff of a block (plane 0: luma, 4x4 to a macroblock; 1, 2: Cb, Cr, 2x2) left of or above */
static inline int h264_nnz_at(const H264Pic *p, int mx, int my, int bx, int by, int plane)
{
    int per = plane ? 2 : 4;
    unsigned mb;

    if (bx < 0) {
        mx--;
        bx += per;
    }
    if (by < 0) {
        my--;
        by += per;
    }
    if (mx < 0 || my < 0) {
        return -1;
    }
    mb = my * p->mbw + mx;
    if (p->kind[mb] == H264_PCM) {
        return 16;
    }
    if (p->kind[mb] != H264_INTRA) {
        return 0;                                   /* skipped, or no residual */
    }
    return p->nnz[mb][plane ? 16 + (plane - 1) * 4 + by * 2 + bx : by * 4 + bx];
}

static inline int h264_nc(const H264Pic *p, int mx, int my, int bx, int by, int plane)
{
    int na = h264_nnz_at(p, mx, my, bx - 1, by, plane), nb = h264_nnz_at(p, mx, my, bx, by - 1, plane);

    return na >= 0 && nb >= 0 ? (na + nb + 1) >> 1 : na >= 0 ? na : nb >= 0 ? nb : 0;
}

/* One macroblock as Intra 16x16 (DC prediction) with what of its residual is not zero, in an I or a P slice */
static inline void h264_cavlc_intra_mb(H264Out *o, H264Pic *p, const H264Src *s, int mx, int my, int qp, bool plain, bool pslice)
{
    unsigned mb = my * p->mbw + mx;
    H264MbLev L;
    int i, b, blk, comp, list[16];

    h264_intra_levels(p, s, mx, my, qp, plain, &L);
    memset(p->nnz[mb], 0, sizeof(p->nnz[mb]));
    for (b = 0; b < 16 && L.cbp_luma; b++) {
        for (i = 1; i < 16; i++) {
            p->nnz[mb][b] += L.lev[b][i] != 0;
        }
    }
    for (comp = 0; comp < 2 && L.cbp_chroma == 2; comp++) {
        for (b = 0; b < 4; b++) {
            for (i = 1; i < 16; i++) {
                p->nnz[mb][16 + comp * 4 + b] += L.clev[comp][b][i] != 0;
            }
        }
    }
    h264_ue(o, (pslice ? 5 : 0) + 1 + 2 + 4 * L.cbp_chroma + (L.cbp_luma ? 12 : 0));   /* I_16x16_2_c_l */
    h264_ue(o, 0);                                  /* intra_chroma_pred_mode: DC */
    h264_se(o, 0);                                  /* mb_qp_delta */
    for (i = 0; i < 16; i++) {
        list[i] = L.dcq[h264_zigzag4[i]];
    }
    h264_cavlc_block(o, list, 16, h264_nc(p, mx, my, 0, 0, 0));
    for (blk = 0; blk < 16 && L.cbp_luma; blk++) {
        int b8 = blk >> 2, sub = blk & 3;
        int bx = (b8 & 1) * 2 + (sub & 1), by = (b8 >> 1) * 2 + (sub >> 1);

        for (i = 0; i < 15; i++) {
            list[i] = L.lev[by * 4 + bx][h264_zigzag4[i + 1]];
        }
        h264_cavlc_block(o, list, 15, h264_nc(p, mx, my, bx, by, 0));
    }
    for (comp = 0; comp < 2 && L.cbp_chroma; comp++) {
        h264_cavlc_block(o, L.cdc[comp], 4, -1);
    }
    for (comp = 0; comp < 2 && L.cbp_chroma == 2; comp++) {
        for (b = 0; b < 4; b++) {
            for (i = 0; i < 15; i++) {
                list[i] = L.clev[comp][b][h264_zigzag4[i + 1]];
            }
            h264_cavlc_block(o, list, 15, h264_nc(p, mx, my, b & 1, b >> 1, 1 + comp));
        }
    }
}

/*
 * The slice data and its trailing bits (the header before it is the caller's, its QP `qp`):
 * kinds[] from h264_plan_as().  An IDR picture codes every macroblock, with its residual as
 * long as `budget` (bytes of the whole output) lasts, then predicted only; a P picture codes
 * what kinds[] says and skips the rest - and skips, to be sent later, what no longer fits.
 * The decoder's picture is kept in r (the reconstruction); kinds[] says afterwards what each
 * macroblock became.
 */
static inline void h264_cavlc_slice_data(H264Out *o, H264Ref *r, const H264Src *s, bool idr, int qp,
                                         uint8_t *kinds, size_t budget)
{
    int mbw = r->mbw, mbh = r->mbh;
    unsigned n = mbw * mbh, mb, run = 0;
    H264Pic pic = { .mbw = mbw, .mbh = mbh, .y = r->ry, .u = r->ru, .v = r->rv, .kind = kinds, .nnz = r->nnz };

    for (mb = 0; mb < n; mb++) {
        int mx = mb % mbw, my = mb / mbw, w = mbw * 16, i, j;
        bool full = o->len + 1600 + (n - mb) * 2 > budget;

        if (!idr && kinds[mb] != H264_SKIP && full) {
            kinds[mb] = H264_SKIP;                  /* no room left in this picture: a later one */
        }
        if (kinds[mb] == H264_SKIP) {
            run++;
            continue;
        }
        if (!idr) {
            h264_ue(o, run);
            run = 0;
        }
        if (kinds[mb] == H264_PCM) {
            h264_ue(o, idr ? 25 : 5 + 25);             /* I_PCM */
            h264_align_zero(o);                         /* pcm_alignment_zero_bit */
            h264_pcm_samples(o, s, mx, my);
            for (j = 0; j < 16; j++) {
                for (i = 0; i < 16; i++) {
                    pic.y[(my * 16 + j) * w + mx * 16 + i] = s->y[(my * 16 + j) * s->ystride + mx * 16 + i];
                }
            }
            for (j = 0; j < 8; j++) {
                for (i = 0; i < 8; i++) {
                    pic.u[(my * 8 + j) * (w / 2) + mx * 8 + i] = h264_src_c(s, s->u, mx * 8 + i, my * 8 + j);
                    pic.v[(my * 8 + j) * (w / 2) + mx * 8 + i] = h264_src_c(s, s->v, mx * 8 + i, my * 8 + j);
                }
            }
            continue;
        }
        h264_cavlc_intra_mb(o, &pic, s, mx, my, qp, kinds[mb] == H264_PRED || full, !idr);
    }
    if (run) {
        h264_ue(o, run);
    }
    h264_trailing(o);
}

/* ---- a stream's own headers (a camera that sends H.264) ---- */

/* a NAL unit's start code and header; what follows is escaped */
static inline void h264_nal(H264Out *o, int ref_idc, int type)
{
    o->escape = false;
    h264_bits(o, 1, 32);
    h264_bits(o, ref_idc << 5 | type, 8);
    o->escape = true;
    o->zeros = 0;
}

/* SPS 0: Baseline (CAVLC) or Main (CABAC), one reference, picture order by decoding order */
static inline void h264_sps(H264Out *o, int mbw, int mbh, int height, bool cabac)
{
    int crop = mbh * 16 - height;

    h264_nal(o, 3, 7);
    h264_bits(o, cabac ? 77 : 66, 8);               /* profile_idc */
    h264_bits(o, cabac ? 0x40 : 0xc0, 8);           /* constraint_set1 (and set0 for Baseline) */
    h264_bits(o, mbw * mbh > 3600 ? 40 : 31, 8);    /* level 3.1, or 4 for more than 720p */
    h264_ue(o, 0);                                  /* seq_parameter_set_id */
    h264_ue(o, 0);                                  /* log2_max_frame_num_minus4 */
    h264_ue(o, 2);                                  /* pic_order_cnt_type */
    h264_ue(o, 1);                                  /* max_num_ref_frames */
    h264_bits(o, 0, 1);                             /* gaps_in_frame_num_value_allowed_flag */
    h264_ue(o, mbw - 1);
    h264_ue(o, mbh - 1);
    h264_bits(o, 1, 1);                             /* frame_mbs_only_flag */
    h264_bits(o, 1, 1);                             /* direct_8x8_inference_flag */
    h264_bits(o, crop > 0, 1);                      /* frame_cropping_flag */
    if (crop > 0) {
        h264_ue(o, 0);
        h264_ue(o, 0);
        h264_ue(o, 0);
        h264_ue(o, crop / 2);
    }
    h264_bits(o, 0, 1);                             /* vui_parameters_present_flag */
    h264_trailing(o);
}

/* PPS 0: the deblocking filter can be switched off in the slice header */
static inline void h264_pps(H264Out *o, bool cabac)
{
    h264_nal(o, 3, 8);
    h264_ue(o, 0);                                  /* pic_parameter_set_id */
    h264_ue(o, 0);                                  /* seq_parameter_set_id */
    h264_bits(o, cabac, 1);                         /* entropy_coding_mode_flag */
    h264_bits(o, 0, 1);                             /* bottom_field_pic_order_in_frame_present_flag */
    h264_ue(o, 0);                                  /* num_slice_groups_minus1 */
    h264_ue(o, 0);                                  /* num_ref_idx_l0_default_active_minus1 */
    h264_ue(o, 0);                                  /* num_ref_idx_l1_default_active_minus1 */
    h264_bits(o, 0, 3);                             /* weighted_pred_flag, weighted_bipred_idc */
    h264_se(o, 0);                                  /* pic_init_qp_minus26 */
    h264_se(o, 0);                                  /* pic_init_qs_minus26 */
    h264_se(o, 0);                                  /* chroma_qp_index_offset */
    h264_bits(o, 1, 1);                             /* deblocking_filter_control_present_flag */
    h264_bits(o, 0, 2);                             /* constrained_intra_pred_flag, redundant_pic_cnt_present_flag */
    h264_trailing(o);
}

/* a picture's one slice: its NAL header and slice header (QP 26 + qp_delta) */
static inline void h264_slice_header(H264Out *o, bool idr, unsigned frame_num, unsigned idr_id, bool cabac,
                                     int qp_delta, bool deblock)
{
    h264_nal(o, idr ? 3 : 2, idr ? 5 : 1);
    h264_ue(o, 0);                                  /* first_mb_in_slice */
    h264_ue(o, idr ? 7 : 5);                        /* slice_type: all I, all P */
    h264_ue(o, 0);                                  /* pic_parameter_set_id */
    h264_bits(o, idr ? 0 : frame_num & 15, 4);      /* frame_num */
    if (idr) {
        h264_ue(o, idr_id & 0xffff);
        h264_bits(o, 0, 2);                         /* no_output_of_prior_pics_flag, long_term_reference_flag */
    } else {
        h264_bits(o, 0, 2);                         /* num_ref_idx_active_override_flag, ref_pic_list_modification_flag_l0 */
        h264_bits(o, 0, 1);                         /* adaptive_ref_pic_marking_mode_flag */
        if (cabac) {
            h264_ue(o, 0);                          /* cabac_init_idc */
        }
    }
    h264_se(o, qp_delta);
    h264_ue(o, deblock ? 0 : 1);                    /* disable_deblocking_filter_idc */
    if (deblock) {
        h264_se(o, 0);
        h264_se(o, 0);
    }
    if (cabac) {
        while (!h264_aligned(o)) {
            h264_bits(o, 1, 1);                     /* cabac_alignment_one_bit */
        }
    }
}

#endif
