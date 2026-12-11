/*
 * Stand-alone test of scribbler_h264.h: pictures encoded both ways (CAVLC: a camera's stream;
 * CABAC with lossy IDR pictures: the X2000's encoder) and written as .h264 files, which
 * an H.264 decoder (ffmpeg) then reads back.
 *
 *   cc -O2 -o /tmp/h264t qemu/hw/misc/scribbler_h264_test.c && /tmp/h264t DIR
 *   then: ffmpeg -i DIR/cavlc.h264 -f rawvideo DIR/cavlc.yuv; the test's own .yuv is the source
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include "scribbler_h264.h"

#define W 320
#define H 184                   /* not a multiple of 16: the bottom is cropped */
#define FRAMES 8

static uint8_t y[W * 192], u[W / 2 * 96], v[W / 2 * 96];

static void draw(int t)
{
    int i, j;

    for (j = 0; j < 192; j++) {
        for (i = 0; i < W; i++) {
            int in = i >= 40 + t * 13 && i < 90 + t * 13 && j >= 50 && j < 110;

            y[j * W + i] = in ? 230 : (uint8_t)(16 + (i * 200 / W) + ((i / 8 + j / 8) & 1) * 10);
        }
    }
    for (j = 0; j < 96; j++) {
        for (i = 0; i < W / 2; i++) {
            u[j * (W / 2) + i] = 128 + (i - 80) / 2;
            v[j * (W / 2) + i] = 128 + (j - 48) / 2 + (i > 20 + t * 6 && i < 45 + t * 6 && j > 25 && j < 55 ? 60 : 0);
        }
    }
}

static int run(const char *dir, bool cabac, size_t tight)
{
    static uint8_t buf[2 << 20];
    char name[512];
    FILE *f, *src;
    H264Ref r = { 0 };
    H264Src s = { y, u, v, W, W / 2, 1 };
    uint8_t kinds[20 * 12];
    int t, mbw = W / 16, mbh = 12, qp = 30;

    snprintf(name, sizeof(name), "%s/%s%s.h264", dir, cabac ? "cabac" : "cavlc", tight ? "-tight" : "");
    f = fopen(name, "wb");
    snprintf(name, sizeof(name), "%s/source.yuv", dir);
    src = fopen(name, "wb");
    if (!f || !src) {
        return 1;
    }
    h264_ref_size(&r, mbw, mbh);
    for (t = 0; t < FRAMES; t++) {
        H264Out o;
        bool idr = t == 0 || t == 5;
        size_t budget = tight ? tight : cabac ? 30000 : sizeof(buf);

        draw(t);
        fwrite(y, 1, W * H, src);
        fwrite(u, 1, W / 2 * H / 2, src);
        fwrite(v, 1, W / 2 * H / 2, src);
        h264_out_init(&o, buf, sizeof(buf), false);
        if (idr) {
            h264_sps(&o, mbw, mbh, H, cabac);
            h264_pps(&o, cabac);
        }
        h264_slice_header(&o, idr, t, t, cabac, qp - 26, cabac);
        if (cabac) {
            h264_plan(&r, &s, idr, budget, kinds);
            h264_cabac_slice_data(&o, &s, mbw, mbh, idr, qp, 0, kinds, budget);
        } else {
            h264_plan_as(&r, &s, idr, budget, kinds, H264_INTRA, H264_INTRA_COST);
            h264_cavlc_slice_data(&o, &r, &s, idr, qp, kinds, budget);
        }
        h264_ref_update(&r, &s, kinds);
        fwrite(buf, 1, o.len, f);
        printf("%s%s frame %d %s: %zu bytes\n", cabac ? "cabac" : "cavlc", tight ? "-tight" : "", t, idr ? "IDR" : "P", o.len);
    }
    fclose(f);
    fclose(src);
    h264_ref_free(&r);
    return 0;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/tmp";

    return run(dir, false, 0) || run(dir, true, 0) || run(dir, false, 2600) || run(dir, true, 3000);
}
