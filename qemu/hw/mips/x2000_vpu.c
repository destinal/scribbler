/*
 * The video unit "helix" at 0x13200000, as far as the firmware uses it: its JPEG decoder,
 * which the boot animation (/usr/bin/boot_display, 230 pictures) and the camera service
 * (cam_app: the camera's MJPEG) decode with, and its H.264 encoder, which cam_app makes the
 * live view, the timelapse and the cloud's pictures with.
 *
 * The kernel's driver reads a JPEG picture's headers itself and writes the H.264 stream's
 * headers itself.  What the hardware gets is a list of register writes in memory (value, then
 * "valid | last | register"), started by writing the list's address to the control register.
 *
 * JPEG: Huffman tables in the unit's own packed form, quantisation tables, the address of the
 * entropy-coded data and of the two planes to decode to (NV12), the number of macroblocks.
 * The last write of the list is the trigger; when the picture is done the unit sets "end of
 * frame | JPEG" in its status and interrupts.  Baseline pictures with 4:2:0 sampling and no
 * restart markers, which is what the driver's set-up allows.
 *
 * H.264: the picture to encode (NV12, its planes and strides), its size in macroblocks, I or
 * P and the QP, the slice header as bytes (which the unit puts out first, escaped like the
 * rest), the CABAC contexts' starting states, and where the stream goes.  The last write
 * (EFE_CTRL with RUN) starts it; at the end the unit gives the stream's length in SDE_CFG9
 * and sets "end of frame" without "JPEG".  The driver writes Main-profile headers (CABAC);
 * the slice data here is the lossless kind of scribbler_h264.h: macroblocks as raw samples
 * or skipped, within the output buffer's size, rather than the real unit's motion search and
 * transforms (its pictures are lossy, these are exact; both decode with any H.264 decoder).
 * What each stream's decoder has is kept here, a stream named by its two reconstruction buffers.
 *
 * The unit works beside the processors, as the real one does: a list runs on a thread of the
 * unit's own, and the unit says it is done (status, interrupt) once that thread has finished
 * and not before about the time the real unit takes - a 720p JPEG picture some 5 ms, an
 * H.264 one some 8 ms.  Until 2026-12-11 the whole picture was done inside the processor's
 * write that starts the list, with the emulator's big lock held: a 720p JPEG picture took that
 * processor 15 ms of the host's (the boot animation's 800x480 ones 6), time the guest lost and
 * its other processor too whenever it needed the lock.  At a K1's boot the boot animation
 * (25 pictures a second) and cam_app (15 a second, each decoded and encoded) kept both
 * processors busy without a break, and now and then cam_app's decoding took longer than the
 * 300 ms it gives a picture (select() in libhardware2's v4l2_jpeg_decoder_work): "Unable to
 * decode video frame", and cam_app quit - no live view, no timelapse until the next start.
 * The decoder "felix" next to it is not modelled.
 *
 * Layouts: Ingenic's driver, drivers/media/platform/ingenic-vcodec/helix (jpgd.c, h264e.c,
 * api/), and the lists Creality's 4.4 kernel writes (seen with a K1C's cam_app).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "hw/core/irq.h"
#include "qemu/main-loop.h"
#include "qemu/rcu.h"
#include "qemu/thread.h"
#include "qemu/timer.h"
#include "system/address-spaces.h"
#include "x2000.h"
#include <math.h>
#include "../misc/scribbler_h264.h"

#define X2000_VPU           0x13200000
#define X2000_IRQ_HELIX     62

#define SCH_GLBC            0x00000
#define CFGC_SW_RESET       0x00004
#define SCH_STAT            0x00034
#define CFGC_ACM_CTRL       0x00084
#define JPGC                0xe0000     /* trigger, set-up, status, addresses ... */
#define JPGC_TRIG           0x00
#define JPGC_STAT           0x08
#define JPGC_BSA            0x0c
#define JPGC_P0A            0x10
#define JPGC_P1A            0x14
#define JPGC_NMCU           0x28
#define JPGC_P0C            0x30
#define JPGC_WIDTH          0x40
#define JPGC_HUFB           0xe1200     /* per table and code length: where its symbols start, less its first code */
#define JPGC_HUFM           0xe1300     /* per table: the first code of each length, packed */
#define JPGC_QMEM           0xe1400
#define JPGC_HUFS           0xe1800     /* symbols: AC 0, twelve shared by the DC tables, AC 1 */

/* the H.264 encoder's registers that the model reads */
#define EMC_FRM_SIZE        0x30000
#define EMC_BS_ADDR         0x30004
#define EMC_RECON_ADDR      0x3000c
#define EMC_BS_SIZE         0x30040
#define EFE_CTRL            0x40000
#define EFE_GEOM            0x40004
#define EFE_RAWY_SBA        0x40010
#define EFE_RAWC_SBA        0x40014
#define EFE_RAWV_SBA        0x40034
#define EFE_RAW_STRD        0x40038
#define EFE_STAT            0x40110
#define DBLK_GSTA           0x70070
#define VMAU_CTX            0x8002c
#define SDE_STAT            0x90000
#define SDE_CFG1            0x90018
#define SDE_CFG5            0x90028
#define SDE_CFG6            0x9002c
#define SDE_CFG7            0x90030
#define SDE_CFG9            0x90038
#define SDE_CFG10           0x9003c
#define H264_STREAMS        4           /* reconstructed pictures kept: one per stream */

#define STAT_ENDF           (1 << 0)
#define STAT_ACFGERR        (1 << 2)
#define STAT_JPGEND         (1 << 4)
#define STAT_BSERR          (1 << 7)

typedef struct X2000Vpu {
    X2000State *s;
    MemoryRegion io;
    uint32_t glbc, stat;
    uint32_t jpgc[0x80 / 4];
    uint32_t hufb[64], hufm[16], hufs[336], qmem[256];

    /* the picture being decoded */
    hwaddr bs;
    uint8_t buf[4096];
    unsigned buf_len, buf_pos;
    uint32_t bits;
    int nbits;
    bool bad;
    uint32_t consumed;
    uint16_t first[4][17], count[4][16];    /* per Huffman table: first code and number of codes of each length */

    /* the H.264 encoder: its registers, the slice header, the contexts' first states */
    uint32_t *regs;
    uint8_t head[64];
    unsigned head_len, head_want;
    uint32_t vmau_ctx[42];
    unsigned vmau_n;
    struct {
        uint32_t lo, hi;                    /* the stream's two reconstruction buffers */
        H264Ref ref;
    } streams[H264_STREAMS];
    unsigned streams_next;

    /*
     * The unit's work: a job (a list, or a trigger written directly) is given to the unit's
     * thread; while it works, the unit's registers and tables are the thread's.  The main
     * loop takes its end (vpu_end(), from a bottom half), and the status and the interrupt
     * come when the real unit would be done (the timer `done`).
     */
    QemuThread thread;
    QemuMutex lock;
    QemuCond cond;
    bool working;                           /* (lock) the thread has a job */
    bool open;                              /* a job given whose end is not yet taken */
    bool job_list;                          /* the job: a list at job_addr, or a write of job_val to job_addr */
    uint32_t job_addr, job_val;
    int64_t job_start;                      /* (virtual ns) when it was given */
    int64_t job_ns;                         /* how long the real unit takes for the picture just done */
    uint32_t pending;                       /* the status of a picture done but not yet said */
    QEMUBH *end_bh;
    QEMUTimer *done;
} X2000Vpu;

static const uint8_t zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

static void vpu_irq(X2000Vpu *v)
{
    qemu_set_irq(v->s->irq[X2000_IRQ_HELIX], v->stat && (v->glbc & (0x3f << 16)));
}

/* ---- the entropy-coded data ---- */

static int next_byte(X2000Vpu *v)
{
    if (v->buf_pos >= v->buf_len) {
        if (address_space_read(&address_space_memory, v->bs, MEMTXATTRS_UNSPECIFIED,
                               v->buf, sizeof(v->buf)) != MEMTX_OK) {
            v->bad = true;
            return 0;
        }
        v->bs += sizeof(v->buf);
        v->buf_len = sizeof(v->buf);
        v->buf_pos = 0;
    }
    v->consumed++;
    return v->buf[v->buf_pos++];
}

static int get_bit(X2000Vpu *v)
{
    if (!v->nbits) {
        int b = next_byte(v);

        if (b == 0xff && next_byte(v) != 0) {   /* a marker: the data has ended early */
            v->bad = true;
            b = 0;
        }
        v->bits = b;
        v->nbits = 8;
    }
    return v->bits >> --v->nbits & 1;
}

static int get_bits(X2000Vpu *v, int n)
{
    int x = 0;

    while (n--) {
        x = x << 1 | get_bit(v);
    }
    return x;
}

/*
 * The tables as the driver writes them: table 0 is AC 0, 1 is DC 0, 2 is AC 1, 3 is DC 1.
 * HUFB[table * 16 + l] is, for codes of l + 1 bits, the place of their first symbol less
 * their first code.  The codes are the canonical ones, so the number of codes of each length
 * follows from two neighbouring entries.
 */
static void huff_setup(X2000Vpu *v)
{
    static const unsigned base[4] = { 0, 162, 174, 162 };
    int t, l;

    for (t = 0; t < 4; t++) {
        unsigned code = 0, place = base[t];

        for (l = 0; l < 16; l++) {
            unsigned n = l < 15 ? (place - 2 * code - v->hufb[t * 16 + l + 1]) & 0x1ff : 256;

            v->first[t][l] = code;
            v->count[t][l] = n;
            place += n;
            code = (code + n) << 1;
        }
    }
}

static int huff_symbol(X2000Vpu *v, int t)
{
    unsigned code = 0;
    int l;

    for (l = 0; l < 16; l++) {
        code = code << 1 | get_bit(v);
        if (code - v->first[t][l] < v->count[t][l]) {
            unsigned sym = v->hufs[(v->hufb[t * 16 + l] + code) & 0x1ff] & 0xff;

            return t & 1 ? (sym >> (t & 2 ? 4 : 0)) & 15 : sym;     /* the DC tables share their entries */
        }
    }
    v->bad = true;
    return 0;
}

static int extend(int x, int s)
{
    return s && x < 1 << (s - 1) ? x - (1 << s) + 1 : x;
}

static void idct(const int *in, uint8_t *out, int stride)
{
    static double c[8][8];
    double tmp[64];
    int x, y, u;

    if (c[0][0] == 0) {
        for (x = 0; x < 8; x++) {
            for (u = 0; u < 8; u++) {
                c[x][u] = (u ? 0.5 : 0.5 * M_SQRT1_2) * cos((2 * x + 1) * u * M_PI / 16);
            }
        }
    }
    for (y = 0; y < 8; y++) {                   /* rows */
        for (x = 0; x < 8; x++) {
            double sum = 0;

            for (u = 0; u < 8; u++) {
                sum += c[x][u] * in[y * 8 + u];
            }
            tmp[y * 8 + x] = sum;
        }
    }
    for (x = 0; x < 8; x++) {                   /* columns */
        for (y = 0; y < 8; y++) {
            double sum = 0;

            for (u = 0; u < 8; u++) {
                sum += c[y][u] * tmp[u * 8 + x];
            }
            out[y * stride + x] = CLAMP((int)floor(sum + 128.5), 0, 255);
        }
    }
}

/* one 8x8 block of a component: Huffman, dequantise, inverse transform */
static void block(X2000Vpu *v, uint32_t pxc, int *pred, uint8_t *out, int stride)
{
    const uint32_t *q = v->qmem + ((pxc >> 2) & 3) * 64;
    int dc = 1 | (pxc & 1) << 1, ac = (pxc & 2);
    int coef[64] = { 0 };
    int k, s;

    s = huff_symbol(v, dc);
    *pred += extend(get_bits(v, s), s);
    coef[0] = *pred * (int)q[0];
    for (k = 1; k < 64 && !v->bad; k++) {
        int rs = huff_symbol(v, ac);

        s = rs & 15;
        if (!s) {
            if (rs != 0xf0) {
                break;                          /* end of block */
            }
            k += 15;
            continue;
        }
        k += rs >> 4;
        if (k > 63) {
            v->bad = true;
            break;
        }
        coef[zigzag[k]] = extend(get_bits(v, s), s) * (int)q[k];
    }
    idct(coef, out, stride);
}

static void jpeg_decode(X2000Vpu *v)
{
    unsigned mbw = (v->jpgc[JPGC_WIDTH / 4] & 0x7fff) + 1;
    unsigned nmcu = v->jpgc[JPGC_NMCU / 4] + 1, mbh = (nmcu + mbw - 1) / mbw;
    const uint32_t *pxc = &v->jpgc[JPGC_P0C / 4];
    unsigned w = mbw * 16, h = mbh * 16, mx, my, i;
    g_autofree uint8_t *luma = NULL, *chroma = NULL;
    int pred[3] = { 0 };
    uint8_t cb[64], cr[64];

    if (!(v->jpgc[JPGC_WIDTH / 4] & 0x8000) || (pxc[0] >> 4 & 15) != 3 || mbw > 256 || mbh > 256) {
        qemu_log_mask(LOG_UNIMP, "x2000-vpu: JPEG set-up not modelled (width %08x, component 0 %02x)\n",
                      v->jpgc[JPGC_WIDTH / 4], pxc[0]);
        v->stat = STAT_ENDF | STAT_JPGEND | STAT_BSERR;
        return;
    }
    luma = g_malloc0(w * h);
    chroma = g_malloc(w * h / 2);
    memset(chroma, 128, w * h / 2);
    v->bs = v->jpgc[JPGC_BSA / 4];
    v->buf_len = v->buf_pos = 0;
    v->nbits = 0;
    v->bad = false;
    v->consumed = 0;
    huff_setup(v);
    for (my = 0; my < mbh && !v->bad; my++) {
        for (mx = 0; mx < mbw && !v->bad; mx++) {
            for (i = 0; i < 4; i++) {
                block(v, pxc[0], &pred[0], luma + (my * 16 + (i >> 1) * 8) * w + mx * 16 + (i & 1) * 8, w);
            }
            block(v, pxc[1], &pred[1], cb, 8);
            block(v, pxc[2], &pred[2], cr, 8);
            for (i = 0; i < 64; i++) {
                uint8_t *p = chroma + (my * 8 + i / 8) * w + mx * 16 + (i % 8) * 2;

                p[0] = cb[i];
                p[1] = cr[i];
            }
        }
    }
    address_space_write(&address_space_memory, v->jpgc[JPGC_P0A / 4], MEMTXATTRS_UNSPECIFIED, luma, w * h);
    address_space_write(&address_space_memory, v->jpgc[JPGC_P1A / 4], MEMTXATTRS_UNSPECIFIED, chroma, w * h / 2);
    v->jpgc[JPGC_STAT / 4] = 0x80000000 | (v->consumed & 0xffffff);
    v->stat = STAT_ENDF | STAT_JPGEND | (v->bad ? STAT_BSERR : 0);
    v->job_ns = 500000 + (int64_t)mbw * mbh * 1250;    /* 720p: about 5 ms */
}

/* ---- the H.264 encoder ---- */

static uint32_t vreg(X2000Vpu *v, uint32_t r)
{
    return v->regs[r / 4];
}

/*
 * The stream a picture belongs to: each encoder instance of the driver has two reconstruction
 * buffers that it alternates (this picture's, and the reference it reads), so the pair names the
 * stream - cam_app's main stream and its timelapse stream, which encodes a picture a layer.
 */
static H264Ref *h264_stream(X2000Vpu *v, uint32_t recon, uint32_t refy, int mbw, int mbh)
{
    uint32_t lo = MIN(recon, refy), hi = MAX(recon, refy);
    unsigned i;

    for (i = 0; i < H264_STREAMS; i++) {
        if (v->streams[i].ref.y && v->streams[i].lo == lo && v->streams[i].hi == hi &&
            v->streams[i].ref.mbw == mbw && v->streams[i].ref.mbh == mbh) {
            return &v->streams[i].ref;
        }
    }
    i = v->streams_next++ % H264_STREAMS;
    v->streams[i].lo = lo;
    v->streams[i].hi = hi;
    v->streams[i].ref.valid = false;
    h264_ref_size(&v->streams[i].ref, mbw, mbh);
    return &v->streams[i].ref;
}

static void h264_encode(X2000Vpu *v)
{
    uint32_t geom = vreg(v, EFE_GEOM), ctrl = vreg(v, EFE_CTRL), strd = vreg(v, EFE_RAW_STRD);
    int mbw = (geom & 0xff) + 1, mbh = ((geom >> 8) & 0xff) + 1, w = mbw * 16, h = mbh * 16;
    int ystride = strd >> 16, cstride = strd & 0xffff, fmt = (ctrl >> 2) & 3;
    bool idr = !(ctrl & (1 << 4));
    int qp = (vreg(v, SDE_CFG1) >> 8) & 0x3f, idc = 0;
    size_t ysize = (size_t)ystride * h, csize = (size_t)cstride * h / 2;
    size_t budget = (size_t)w * h / 2 - 4096, cap;
    uint32_t bs = vreg(v, EMC_BS_ADDR) & ~3u;
    g_autofree uint8_t *yp = NULL, *cp = NULL, *vp = NULL, *out = NULL, *kinds = NULL;
    H264Src src;
    H264Out o;
    H264Ref *r;
    unsigned i;

    if (vreg(v, EMC_BS_SIZE) && vreg(v, EMC_BS_SIZE) * 1024 < budget) {
        budget = vreg(v, EMC_BS_SIZE) * 1024;
    }
    if (fmt == 0 || ystride < w || cstride < (fmt == 1 ? w / 2 : w) || v->head_len < 5) {
        qemu_log_mask(LOG_UNIMP, "x2000-vpu: H.264 set-up not modelled (control %08x, strides %08x, header %u bytes)\n",
                      ctrl, strd, v->head_len);
        v->stat = STAT_ENDF | STAT_BSERR;
        return;
    }
    yp = g_malloc(ysize);
    cp = g_malloc(fmt == 1 ? csize / 2 : csize);
    address_space_read(&address_space_memory, vreg(v, EFE_RAWY_SBA), MEMTXATTRS_UNSPECIFIED, yp, ysize);
    address_space_read(&address_space_memory, vreg(v, EFE_RAWC_SBA), MEMTXATTRS_UNSPECIFIED, cp, fmt == 1 ? csize / 2 : csize);
    src = (H264Src){ .y = yp, .ystride = ystride, .cstride = cstride };
    if (fmt == 1) {                                     /* 4:2:0 planar */
        vp = g_malloc(csize / 2);
        address_space_read(&address_space_memory, vreg(v, EFE_RAWV_SBA), MEMTXATTRS_UNSPECIFIED, vp, csize / 2);
        src.u = cp;
        src.v = vp;
        src.cstep = 1;
    } else {                                            /* NV12, NV21 */
        src.u = cp + (fmt == 3);
        src.v = cp + (fmt == 2);
        src.cstep = 2;
    }
    if (!idr && v->vmau_n >= 10) {
        uint32_t pre[7];

        for (i = 0; i < 7; i++) {
            pre[i] = v->vmau_ctx[i];                    /* contexts 14..20 */
        }
        idc = h264_cabac_idc_of(pre, qp);
        if (idc < 0) {
            qemu_log_mask(LOG_UNIMP, "x2000-vpu: CABAC contexts not those of any cabac_init_idc\n");
            idc = 0;
        }
    }
    /* the reconstruction goes where the deblocking writes it; a P picture's reference is the
     * buffer the motion search reads */
    r = h264_stream(v, vreg(v, 0x60008), vreg(v, 0x10014), mbw, mbh);
    kinds = g_malloc((size_t)mbw * mbh);
    h264_plan(r, &src, idr, budget, kinds);
    cap = budget + 4096;
    out = g_malloc(cap);
    h264_out_init(&o, out, cap, false);
    /* the header as given: its start code's 00 ff 00 01 (the driver puts 00 00 00 01 there
     * after the picture, so that no escape goes into it), then escaped like the slice data */
    for (i = 0; i < 4; i++) {
        h264_byte(&o, v->head[i]);
    }
    o.escape = true;
    o.zeros = 0;
    for (; i < v->head_len; i++) {
        h264_byte(&o, v->head[i]);
    }
    h264_cabac_slice_data(&o, &src, mbw, mbh, idr, qp, idc, kinds, budget);
    for (i = 0; i < 16; i++) {
        h264_emit(&o, 0);                               /* trailing zeros: room for a driver adding lengths */
    }
    if (o.len > cap) {
        qemu_log_mask(LOG_GUEST_ERROR, "x2000-vpu: H.264 picture over its buffer (%zu bytes)\n", o.len);
        o.len = cap;
    }
    address_space_write(&address_space_memory, bs, MEMTXATTRS_UNSPECIFIED, out, o.len);
    h264_ref_update(r, &src, kinds);
    v->regs[SDE_CFG9 / 4] = o.len - 16;
    v->regs[SDE_CFG10 / 4] = 0;
    v->regs[SDE_STAT / 4] |= 1 << 1;                    /* the stream's end */
    v->regs[DBLK_GSTA / 4] |= 1;
    v->stat = STAT_ENDF;
    v->job_ns = 500000 + (int64_t)mbw * mbh * 2000;    /* 720p: about 8 ms */
}

/* ---- registers ---- */

static void vpu_reg_write(X2000Vpu *v, uint32_t reg, uint32_t val)
{
    if (reg >= JPGC_HUFS && reg < JPGC_HUFS + 4 * 336) {
        v->hufs[(reg - JPGC_HUFS) / 4] = val;
    } else if (reg >= JPGC_QMEM && reg < JPGC_QMEM + 4 * 256) {
        v->qmem[(reg - JPGC_QMEM) / 4] = val;
    } else if (reg >= JPGC_HUFM && reg < JPGC_HUFM + 4 * 16) {
        v->hufm[(reg - JPGC_HUFM) / 4] = val;
    } else if (reg >= JPGC_HUFB && reg < JPGC_HUFB + 4 * 64) {
        v->hufb[(reg - JPGC_HUFB) / 4] = val & 0x1ff;
    } else if (reg >= JPGC && reg < JPGC + 0x80) {
        v->jpgc[(reg - JPGC) / 4] = val;
        if (reg == JPGC + JPGC_TRIG && (val & 2)) {
            jpeg_decode(v);
        }
    } else if (reg == SCH_GLBC) {
        v->glbc = val;
    } else if (reg == SDE_CFG5) {                     /* the slice header: 1 begins it, 2 ends it */
        if (val == 1) {
            v->head_len = 0;
        }
    } else if (reg == SDE_CFG6) {
        v->head_want = MIN(val + 1, sizeof(v->head));
    } else if (reg == SDE_CFG7) {
        unsigned i;

        for (i = 0; i < 4 && v->head_len < v->head_want; i++) {
            v->head[v->head_len++] = val >> (8 * i);
        }
    } else if (reg == VMAU_CTX) {                     /* a queue: the first ten are mb_type's */
        if (v->vmau_n < ARRAY_SIZE(v->vmau_ctx)) {
            v->vmau_ctx[v->vmau_n++] = val;
        }
    } else if (reg < 0x100000) {
        if (reg == SDE_STAT) {
            v->vmau_n = 0;                              /* a new picture's list */
        }
        v->regs[reg / 4] = val;
        if (reg == EFE_CTRL && (val & 3) == 3) {
            h264_encode(v);
        }
    }
}

/* the list of register writes the driver prepared */
static void vpu_run_list(X2000Vpu *v, hwaddr list)
{
    uint32_t e[2];
    int n;

    for (n = 0; n < 4096; n++, list += 8) {
        if (address_space_read(&address_space_memory, list, MEMTXATTRS_UNSPECIFIED, e, 8) != MEMTX_OK ||
            !(le32_to_cpu(e[1]) & 0x80000000)) {
            v->stat = STAT_ENDF | STAT_ACFGERR;
            return;
        }
        vpu_reg_write(v, le32_to_cpu(e[1]) & 0xffffc, le32_to_cpu(e[0]));
        if (le32_to_cpu(e[1]) & 0x40000000) {
            return;
        }
    }
}

/* ---- the unit's thread ---- */

static bool vpu_is_trigger(uint32_t reg, uint32_t val)
{
    return (reg == JPGC + JPGC_TRIG && (val & 2)) || (reg == EFE_CTRL && (val & 3) == 3);
}

static void *vpu_thread(void *opaque)
{
    X2000Vpu *v = opaque;

    rcu_register_thread();
    qemu_mutex_lock(&v->lock);
    for (;;) {
        while (!v->working) {
            qemu_cond_wait(&v->cond, &v->lock);
        }
        qemu_mutex_unlock(&v->lock);
        if (v->job_list) {
            vpu_run_list(v, v->job_addr);
        } else {
            vpu_reg_write(v, v->job_addr, v->job_val);
        }
        qemu_mutex_lock(&v->lock);
        v->working = false;
        qemu_cond_broadcast(&v->cond);
        qemu_bh_schedule(v->end_bh);
    }
    return NULL;
}

/*
 * (big lock held) the thread has finished: the job's status goes out when the real unit would be
 * done.  False while the thread still works (what the job writes is the thread's until then).
 */
static bool vpu_end(X2000Vpu *v)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    bool working;

    qemu_mutex_lock(&v->lock);
    working = v->working;
    qemu_mutex_unlock(&v->lock);
    if (working) {
        return false;
    }
    if (!v->open) {
        return true;
    }
    v->open = false;
    v->pending = v->stat;
    v->stat = 0;
    if (v->pending && v->job_ns && now < v->job_start + v->job_ns) {
        timer_mod(v->done, v->job_start + v->job_ns);
    } else {
        v->stat = v->pending;
        v->pending = 0;
    }
    return true;
}

static void vpu_end_bh(void *opaque)
{
    X2000Vpu *v = opaque;

    if (vpu_end(v)) {
        vpu_irq(v);
    }
}

static void vpu_done(void *opaque)
{
    X2000Vpu *v = opaque;

    v->stat |= v->pending;
    v->pending = 0;
    vpu_irq(v);
}

/*
 * (big lock held) a register touched while the unit works: its job is finished first.  The
 * driver does not do that (it waits for the interrupt); the big lock is let go meanwhile, as
 * the job's own reads and writes of memory may need it.
 */
static void vpu_finish(X2000Vpu *v)
{
    if (qatomic_read(&v->working)) {
        bql_unlock();
        qemu_mutex_lock(&v->lock);
        while (v->working) {
            qemu_cond_wait(&v->cond, &v->lock);
        }
        qemu_mutex_unlock(&v->lock);
        bql_lock();
    }
    vpu_end(v);
}

/* (big lock held) a job given to the unit's thread; its interrupt is down until the job's end */
static void vpu_start(X2000Vpu *v, bool list, uint32_t addr, uint32_t val)
{
    timer_del(v->done);
    v->stat = v->pending = 0;
    vpu_irq(v);
    v->job_list = list;
    v->job_addr = addr;
    v->job_val = val;
    v->job_ns = 0;
    v->job_start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    v->open = true;
    qemu_mutex_lock(&v->lock);
    v->working = true;
    qemu_cond_broadcast(&v->cond);
    qemu_mutex_unlock(&v->lock);
}

/* ---- the processors' side ---- */

static uint64_t vpu_read(void *opaque, hwaddr addr, unsigned size)
{
    X2000Vpu *v = opaque;

    vpu_finish(v);
    switch (addr) {
    case SCH_GLBC: return v->glbc;
    case CFGC_SW_RESET: return 4;               /* the bus is idle: a reset has always finished */
    case SCH_STAT: return v->stat;
    }
    if (addr >= JPGC && addr < JPGC + 0x80) {
        return v->jpgc[(addr - JPGC) / 4];
    }
    if (addr < 0x100000) {
        return v->regs[addr / 4];
    }
    return 0;
}

static void vpu_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    X2000Vpu *v = opaque;

    vpu_finish(v);
    switch (addr) {
    case CFGC_SW_RESET:
        if (val & 2) {
            timer_del(v->done);
            v->stat = v->pending = 0;
        }
        break;
    case CFGC_ACM_CTRL:
        if (val & 1) {
            vpu_start(v, true, val & 0xffffff80, 0);
            return;
        }
        break;
    default:
        if (vpu_is_trigger(addr, val)) {
            vpu_start(v, false, addr, val);
            return;
        }
        vpu_reg_write(v, addr, val);
    }
    vpu_irq(v);
}

static const MemoryRegionOps vpu_ops = {
    .read = vpu_read, .write = vpu_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4, .impl.max_access_size = 4,
};

void x2000_vpu_reset(X2000State *s)
{
    X2000Vpu *v = s->vpu;

    vpu_finish(v);
    timer_del(v->done);
    v->glbc = v->stat = v->pending = 0;
    memset(v->jpgc, 0, sizeof(v->jpgc));
    memset(v->regs, 0, 0x100000);
    vpu_irq(v);
}

void x2000_vpu_init(X2000State *s, MemoryRegion *sysmem)
{
    X2000Vpu *v = g_new0(X2000Vpu, 1);

    s->vpu = v;
    v->s = s;
    v->regs = g_malloc0(0x100000);
    qemu_mutex_init(&v->lock);
    qemu_cond_init(&v->cond);
    v->end_bh = qemu_bh_new(vpu_end_bh, v);
    v->done = timer_new_ns(QEMU_CLOCK_VIRTUAL, vpu_done, v);
    qemu_thread_create(&v->thread, "helix", vpu_thread, v, QEMU_THREAD_DETACHED);
    memory_region_init_io(&v->io, OBJECT(s), &vpu_ops, v, "x2000.helix", 0x100000);
    memory_region_add_subregion(sysmem, X2000_VPU, &v->io);
}
