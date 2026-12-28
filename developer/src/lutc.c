/* lutc.c - see lutc.h. */
#include "lutc.h"

/* lattice cell of a Q8 8-bit code: nodes at 0, 32, .., 224 and 255 (the last cell is 31 codes wide). f in 0..256 */
static int cell(int q8, int *f)
{
    if (q8 <= 0) { *f = 0; return 0; }
    if (q8 >= 255 << 8) { *f = 256; return 7; }
    if (q8 >= 224 << 8) { int f2 = (q8 - (224 << 8)) / 31; *f = f2 > 256 ? 256 : f2; return 7; }
    *f = (q8 & ((32 << 8) - 1)) >> 5; return q8 >> 13;
}
void lut9_sample(const lu8 *t, int yq8, int cbq8, int crq8, int out[3])
{
    int fy, fb, fr, ky = cell(yq8, &fy), kb = cell(cbq8, &fb), kr = cell(crq8, &fr);
    for (int c = 0; c < 3; c++) {
        int acc = 0;                                            /* sum w * v, w <= 2^24, v <= 63: < 2^31 */
        for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) for (int d = 0; d < 2; d++) {
            int w = (a ? fy : 256 - fy) * (b ? fb : 256 - fb) * (d ? fr : 256 - fr);
            if (w) acc += w * t[(((ky + a) * 9 + kb + b) * 9 + kr + d) * 3 + c];
        }
        out[c] = (acc + (1 << 15)) >> 16;                       /* 2^24 weight -> Q8 */
    }
}
/* 6-bit value -> 8-bit code in Q8, the inverse of the lattice: 4 v up to node 7 (56 = 224), then the 31-code wide last
 * cell spread over 7 steps (63 = 255): continuous, and exact at every node so identity tables compose exactly */
static int code_q8(int v) { return v <= 56 ? v << 10 : (224 << 8) + (v - 56) * 31 * 256 / 7; }
static int q8_code(int q8v)  /* Q8 6-bit value -> 8-bit code, rounded */
{ int c = q8v <= 56 << 8 ? (q8v * 4 + 128) >> 8 : 224 + ((q8v - (56 << 8)) * 31 / 7 + 128) / 256; return c < 0 ? 0 : c > 255 ? 255 : c; }
void lut9_compose(const lu8 *a, const lu8 *b, lu8 *out)
{
    for (int i = 0; i < 729; i++) {
        const lu8 *e = a + 3 * i; int o[3];
        lut9_sample(b, code_q8(e[0]), code_q8(e[1]), code_q8(e[2]), o);
        for (int c = 0; c < 3; c++) { int v = (o[c] + 128) >> 8; out[3 * i + c] = (lu8)(v < 0 ? 0 : v > 63 ? 63 : v); }
    }
}
void lut9_identity(lu8 *dst)
{
    for (int iy = 0, i = 0; iy < 9; iy++) for (int ib = 0; ib < 9; ib++) for (int ir = 0; ir < 9; ir++, i += 3) {
        dst[i] = (lu8)(iy * 8 > 63 ? 63 : iy * 8); dst[i + 1] = (lu8)(ib * 8 > 63 ? 63 : ib * 8); dst[i + 2] = (lu8)(ir * 8 > 63 ? 63 : ir * 8);
    }
}
void lut9_blend(const lu8 *base, const lu8 *src, lu8 *dst, int s)
{
    if (s < 0) s = 0; if (s > 100) s = 100;
    for (int i = 0; i < LUT9_BYTES; i++) {
        int t = base[i], v = t * 100 + ((int)src[i] - t) * s; v = (v + (v >= 0 ? 50 : -50)) / 100;
        dst[i] = (lu8)(v < 0 ? 0 : v > 63 ? 63 : v);
    }
}
void lut9_strength(const lu8 *src, lu8 *dst, int s)
{
    if (s < 0) s = 0; if (s > 100) s = 100;
    for (int iy = 0, i = 0; iy < 9; iy++) for (int ib = 0; ib < 9; ib++) for (int ir = 0; ir < 9; ir++, i += 3) {
        int id[3] = { iy * 8 > 63 ? 63 : iy * 8, ib * 8 > 63 ? 63 : ib * 8, ir * 8 > 63 ? 63 : ir * 8 };
        for (int c = 0; c < 3; c++) { int t = id[c], v = t * 100 + ((int)src[i + c] - t) * s; v = (v + (v >= 0 ? 50 : -50)) / 100; dst[i + c] = (lu8)(v < 0 ? 0 : v > 63 ? 63 : v); }
    }
}
int lut9_luma_q4(const lu8 *t, int y)
{
    int o[3]; lut9_sample(t, y << 8, 128 << 8, 128 << 8, o);
    int v = o[0] <= 56 << 8 ? o[0] >> 2 : (224 << 4) + (o[0] - (56 << 8)) * 31 / 7 / 16;   /* Q8 6-bit -> Q4 8-bit */
    return v < 0 ? 0 : v > 4080 ? 4080 : v;
}
void lut9_apply_ycc(const lu8 *t, int y, int cb, int cr, int *oy, int *ocb, int *ocr)
{
    int o[3]; lut9_sample(t, y << 8, cb << 8, cr << 8, o);
    *oy = q8_code(o[0]); *ocb = q8_code(o[1]); *ocr = q8_code(o[2]);
}
static int atan2_deg(int y, int x)
{
    int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, a;
    if (ax == 0 && ay == 0) return 0;
    if (ax >= ay) { int t = (ay << 8) / ax; a = (t * 45 + ((t * (256 - t)) >> 4) + 128) >> 8; }
    else { int t = (ax << 8) / ay; a = 90 - ((t * 45 + ((t * (256 - t)) >> 4) + 128) >> 8); }
    if (x < 0) a = 180 - a;
    if (y < 0) a = 360 - a;
    return a >= 360 ? a - 360 : a;
}
void lut9_apply_hsl_luma(lu8 *t, const int luma[8])
{
    /* BT.601 YCbCr hue angles (0=+Cb, 90=+Cr): Violet, Magenta, Red, Orange, Yellow, Green, Cyan, Blue */
    static const short H_DEG[8] = { 22, 52, 109, 139, 171, 232, 289, 351 };
    static const lu8   H_IDX[8] = {  6,  7,   0,   1,   2,   3,   4,   5 };
    for (int ib = 0; ib < 9; ib++) {
        int cb = (ib == 8 ? 63 : ib * 8) - 32;
        for (int ir = 0; ir < 9; ir++) {
            int cr = (ir == 8 ? 63 : ir * 8) - 32;
            int r2 = cb * cb + cr * cr;
            if (!r2) continue;
            int deg = atan2_deg(cr, cb), d0, d1, b0, b1;
            if (deg < H_DEG[0]) { d0 = H_DEG[7] - 360; b0 = H_IDX[7]; d1 = H_DEG[0]; b1 = H_IDX[0]; }
            else if (deg >= H_DEG[7]) { d0 = H_DEG[7]; b0 = H_IDX[7]; d1 = H_DEG[0] + 360; b1 = H_IDX[0]; }
            else { int k = 0; while (k < 6 && deg >= H_DEG[k + 1]) k++; d0 = H_DEG[k]; b0 = H_IDX[k]; d1 = H_DEG[k + 1]; b1 = H_IDX[k + 1]; }
            int lv = (luma[b0] * (d1 - deg) + luma[b1] * (deg - d0)) / (d1 - d0);
            if (!lv) continue;
            int ws = (r2 * 256) / (r2 + 64);
            int lws = lv * ws;
            for (int iy = 0; iy < 9; iy++) {
                lu8 *e = t + ((iy * 9 + ib) * 9 + ir) * 3;
                int y = e[0];
                if (y <= 0 || y >= 63) continue;
                int wy = (y * (63 - y) * 256) / 992;
                int num = lws * wy;
                int dy = (num + (num >= 0 ? 81920 : -81920)) / 163840;
                int ny = y + dy;
                e[0] = (lu8)(ny < 0 ? 0 : ny > 63 ? 63 : ny);
            }
        }
    }
}
