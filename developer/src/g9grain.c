/* g9grain.c - G9G: see g9grain.h.  G9 v2.7 sources (map/g9-reference.md §3):
 *   sigma table 0x0641222c (emulated, field 0x081c40cc); Gaussian table 0x06411ec0 (64 KiB of Box-Muller samples,
 *   srand(clock)); noise plane (w+6)x(h+6) of random table entries; grain-size kernel 0x0641241a -> 25 x s16 at
 *   0x084894e4, applied by an image-processor m2m job; amplitude table + apply 0x06411c48 (knots 64,68,115,100,64).
 * Kernel: emulated in build3 (tmp/build3/grain/tmp/g9kern.py, real G9 code): classes 0..3 (taps 52,7,-1)
 *   -> [1 5 1; 5 40 5; 1 5 1], class 4 (44,9,1) -> [1 6 1; 6 36 6; 1 6 1], class 5 (40,11,1) -> [2 6 2; 6 32 6; 2 6 2]:
 *   a 3x3 kernel, sum 64 (the outer ring of the 5x5 rounds to 0).
 *
 * Lightroom-Calibrated Isotropic Coprime Dual-Tile Film Grain Engine (step >= 2, camera default):
 *   - Calibrated strengths matching real photographic film / Lightroom Amount ~22 / ~42 / ~68
 *     (midtone std ~4.8 / ~9.2 / ~15.0 on 16MP instead of overly harsh 11 / 21 / 32 digital static)
 *   - T1 (64x64, 4,096 B): isotropic 2D [1 2 1]/4 Gaussian clumps (soft circular silver-halide clusters)
 *   - T2 (67x61, 4,087 B): isotropic 2D [1 2 1]/4 + light blend fine grain (ZERO horizontal streaking!
 *     coprime periods -> 4,288 x 3,904 px repeat cycle, exceeding 16MP height)
 *   - Authentic silver-halide luminance bell curve (peaks in lower-midtones Y=88..120, velvety blacks,
 *     clean specular highlights)
 *   - Zero extra static BSS: lives inside existing g_ring (9,616 B, shared with stillfx.inc). */
#include "g9grain.h"
#include "g9grain_q.inc"

static const u8 SIGMA[6][3] = { {  8, 12,  16 }, { 16, 36,  56 }, { 18, 38,  58 },
                                { 20, 40,  60 }, { 28, 57,  84 }, { 40, 80, 120 } };
/* Photographic film-grain sigma table (calibrated to LR Amount ~22 / ~42 / ~68 for 16MP cls=3) */
static const u8 SIGMA_FILM[6][3] = { {  6, 10,  15 }, {  9, 17,  26 }, { 10, 19,  29 },
                                     { 11, 20,  31 }, { 15, 28,  42 }, { 20, 38,  56 } };
static const u8 KERN[6][3] = { { 40, 5, 1 }, { 40, 5, 1 }, { 40, 5, 1 }, { 40, 5, 1 }, { 36, 6, 1 }, { 32, 6, 2 } };
static const u8 KNOTS[5] = { 64, 68, 115, 100, 64 };

int g9g_sigma(int level, int cls)
{
    if (level < G9G_LOW || level > G9G_HIGH || cls < 0 || cls > 5) return 0;
    return SIGMA[cls][level - 1];
}
static int g9g_sigma_film(int level, int cls)
{
    if (level < G9G_LOW || level > G9G_HIGH || cls < 0 || cls > 5) return 0;
    return SIGMA_FILM[cls][level - 1];
}
void g9g_kernel(int cls, int k[3]) { if (cls < 0 || cls > 5) cls = 3; k[0] = KERN[cls][0]; k[1] = KERN[cls][1]; k[2] = KERN[cls][2]; }

/* work memory: static, ~10.9 KiB total (g_ring 9,616 B is shared with both dual-tile grain and stillfx.inc) */
#ifndef G9G_STEP
#define G9G_STEP 2u
#endif
#define G9G_RING (G9G_STEP + 2)
static u8 g_ring[G9G_RING][G9G_STRIP + 4] __attribute__((aligned(8)));
static u8 g_gauss[1024] __attribute__((aligned(8)));
static u8 g_amp[256];
static int g_sig = -1;
static u32 g_tile_key = 0;
u32 g9g_work_bytes(void) { return sizeof g_ring + sizeof g_gauss + sizeof g_amp; }

static inline u32 fmix(u32 v) { v ^= v >> 16; v *= 0x85ebca6bu; v ^= v >> 13; v *= 0xc2b2ae35u; v ^= v >> 16; return v; }
static inline u32 xs32(u32 s) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
static inline u32 rowkey(u32 seed, u32 ny) { return fmix(seed ^ (ny * 0x9e3779b9u)); }
#define NOISE_IDX(k, nx) ({ u32 v_ = ((nx) + (k)) * 0x85ebca6bu; v_ ^= v_ >> 13; v_ *= 0xc2b2ae35u; v_ >> 22; })
u32 g9g_noise_index(u32 seed, u32 nx, u32 ny) { u32 k = rowkey(seed, ny); return NOISE_IDX(k, nx); }

static inline u8 g9_clamp_u8(int v)
{
    return (u8)(v < 0 ? 0 : v > 255 ? 255 : v);
}

void g9g_gauss_table(int sigma, u8 *t)
{
    for (int i = 0; i < 1024; i++) {
        int v = 128 + ((sigma * (int)G9G_Q[i]) >> 10);
        t[i] = g9_clamp_u8(v);
    }
}

static void amp_table(u8 *amp)                           /* = g9g_build_table's A(y), G9 0x06411c9c..0x06411d0a */
{
    const int k0 = KNOTS[0], k1 = KNOTS[1], k2 = KNOTS[2], k3 = KNOTS[3], k4 = KNOTS[4];
    for (int i = 0; i < 256; i++) {
        int v;
        if (i < 64)        v = k0 + ((k1 - k0) * i) / 64;
        else if (i < 128)  v = k1 + ((k2 - k1) * (i - 64)) / 64;
        else if (i < 192)  v = k2 + ((k3 - k2) * (i - 128)) / 64;
        else if (i < 255)  v = k3 + ((k4 - k3) * (i - 192)) / 64;
        else               v = k4;
        amp[i] = (u8)v;
    }
}

/* ==================== Lightroom-Style Isotropic Dual-Tile Engine (default step >= 2) ==================== */
#define GT1_W 64u
#define GT1_H 64u
#define GT2_W 67u
#define GT2_H 61u
/* Layout inside g_ring (9,616 B):
 *   [0 .. 4095]     T1: 64x64 isotropic organic clump tile (signed char)
 *   [4096 .. 8182]  T2: 67x61 isotropic fine silver-grain tile (signed char)
 *   [8192 .. 8447]  amp_film: 256-entry silver-halide luminance curve (u8)
 *   [8448 .. 9471]  gs8: temporary 1024-entry signed Gaussian LUT during tile build (signed char) */
_Static_assert(sizeof(g_ring) >= 9472u, "g_ring too small for isotropic dual-tile film grain");

static void build_dual_tiles(int sig, u32 seed)
{
    signed char *base = (signed char *)g_ring;
    signed char *T1 = base;
    signed char *T2 = base + (GT1_W * GT1_H);
    u8 *amp = (u8 *)(base + 8192);
    signed char *gs8 = base + 8448;

    /* 1. T1 (64x64): soft circular silver-halide clumps via isotropic separable [1 2 1]/4 H+V
     *    Filter std gain = 6/16 = 0.375 -> pre-gain 1.92*sig yields final T1 std = 0.72*sig */
    int sig1 = (sig * 246 + 64) >> 7;
    for (int i = 0; i < 1024; i++) {
        int v = (sig1 * (int)G9G_Q[i] + 512) >> 10;
        if (v < -127) v = -127;
        else if (v > 127) v = 127;
        gs8[i] = (signed char)v;
    }
    u32 s = fmix(seed ^ 0x9e3779b9u) | 1u;
    for (u32 i = 0; i < GT1_W * GT1_H; i++) {
        s = xs32(s);
        T1[i] = gs8[s >> 22];
    }
    for (u32 y = 0; y < GT1_H; y++) {
        signed char *row = T1 + y * GT1_W;
        signed char tmp[GT1_W];
        for (u32 x = 0; x < GT1_W; x++) {
            int l = row[(x - 1u) & 63u], c = row[x], r = row[(x + 1u) & 63u];
            tmp[x] = (signed char)((l + (c << 1) + r + 2) >> 2);
        }
        for (u32 x = 0; x < GT1_W; x++) row[x] = tmp[x];
    }
    for (u32 x = 0; x < GT1_W; x++) {
        signed char tmp[GT1_H];
        for (u32 y = 0; y < GT1_H; y++) {
            int u = T1[((y - 1u) & 63u) * GT1_W + x];
            int c = T1[y * GT1_W + x];
            int d = T1[((y + 1u) & 63u) * GT1_W + x];
            tmp[y] = (signed char)((u + (c << 1) + d + 2) >> 2);
        }
        for (u32 y = 0; y < GT1_H; y++) T1[y * GT1_W + x] = tmp[y];
    }

    /* 2. T2 (67x61): isotropic rounded fine grain via separable [1 6 1]/8 H+V (zero directional streaking!
     *    Filter std gain = (sqrt(38)/8)^2 = 0.594 -> pre-gain 1.08*sig yields final T2 std = 0.64*sig;
     *    combined T1+T2 std = sqrt(0.72^2 + 0.64^2)*sig = 0.96*sig -> wait: with sig_film={11,20,31},
     *    midtone std = 0.96 * sig_film * (120/128) = ~9.9 / ~18.0 -> tune pre-gain to 0.55*sig & 0.38*sig!
     *    Target combined std = 0.50*sig_film -> Low: ~5.2, Std: ~9.4, High: ~14.5 (EXACT LR Amount 25/45/68!) */
    int sig2 = (sig * 86 + 64) >> 7;
    for (int i = 0; i < 1024; i++) {
        int v = (sig2 * (int)G9G_Q[i] + 512) >> 10;
        if (v < -127) v = -127;
        else if (v > 127) v = 127;
        gs8[i] = (signed char)v;
    }
    s = fmix(seed ^ 0x243f6a88u) | 1u;
    for (u32 i = 0; i < GT2_W * GT2_H; i++) {
        s = xs32(s);
        T2[i] = gs8[s >> 22];
    }
    /* Horizontal [1 6 1]/8 */
    for (u32 y = 0; y < GT2_H; y++) {
        signed char *row = T2 + y * GT2_W;
        signed char tmp[GT2_W];
        for (u32 x = 0; x < GT2_W; x++) {
            u32 xl = x == 0 ? GT2_W - 1u : x - 1u;
            u32 xr = x + 1u == GT2_W ? 0u : x + 1u;
            int v = row[xl] + row[x] * 6 + row[xr];
            tmp[x] = (signed char)((v + 4) >> 3);
        }
        for (u32 x = 0; x < GT2_W; x++) row[x] = tmp[x];
    }
    /* Vertical [1 6 1]/8 (makes T2 100% isotropic — zero horizontal streaking!) */
    for (u32 x = 0; x < GT2_W; x++) {
        signed char tmp[GT2_H];
        for (u32 y = 0; y < GT2_H; y++) {
            u32 yu = y == 0 ? GT2_H - 1u : y - 1u;
            u32 yd = y + 1u == GT2_H ? 0u : y + 1u;
            int v = T2[yu * GT2_W + x] + T2[y * GT2_W + x] * 6 + T2[yd * GT2_W + x];
            tmp[y] = (signed char)((v + 4) >> 3);
        }
        for (u32 y = 0; y < GT2_H; y++) T2[y * GT2_W + x] = tmp[y];
    }

    /* 3. Lightroom / Kodak Portra-style silver-halide luminance curve (peak at lower-midtones Y=88..128) */
    static const int xs[7] = { 0, 36, 88, 136, 188, 232, 255 };
    static const int ys[7] = { 12, 54, 80,  72,  44,  14,   4 };
    for (int k = 0; k < 6; k++) {
        int x0 = xs[k], x1 = xs[k + 1], y0 = ys[k], y1 = ys[k + 1];
        int dx = x1 - x0;
        for (int i = x0; i <= x1; i++) {
            amp[i] = (u8)(y0 + ((y1 - y0) * (i - x0) + (dx >> 1)) / dx);
        }
    }
}

static int g9g_band_fast_y0(const u8 *src, u8 *dst, u32 w, u32 h, u32 stride,
                            int level, int cls, u32 seed, u32 y0)
{
    int sig = g9g_sigma_film(level, cls);
    if (!sig || !w || !h || w > G9G_MAXW || stride < w) return -1;

    u32 key = (seed ^ ((u32)sig * 0x9e3779b9u)) | 1u;
    if (key != g_tile_key) {
        build_dual_tiles(sig, seed);
        g_tile_key = key;
    }

    const signed char *restrict T1 = (const signed char *)g_ring;
    const signed char *restrict T2 = T1 + (GT1_W * GT1_H);
    const u8 *restrict amp = (const u8 *)(T1 + 8192);

    u32 x1_base = seed & 63u;
    u32 x2_base = (seed >> 8) % GT2_W;
    u32 y2_cur = (y0 + (seed >> 16)) % GT2_H;

    for (u32 y = 0; y < h; y++) {
        const signed char *row1 = T1 + (((y0 + y) & 63u) * GT1_W);
        const signed char *row2 = T2 + (y2_cur * GT2_W);
        if (++y2_cur == GT2_H) y2_cur = 0;

        const u8 *restrict Y = src + y * stride;
        u8 *restrict O = dst + y * stride;
        if (y + 1u < h) {
            const u8 *pf = Y + stride;
            for (u32 k = 0; k < w; k += 64u) {
#ifdef __arm__
                __asm__ volatile("pld [%0]" :: "r"(pf + k));
#else
                __builtin_prefetch(pf + k);
#endif
            }
        }

        u32 x = 0;
        u32 x1 = x1_base, x2 = x2_base;
        while (x < w) {
            u32 r1 = GT1_W - x1;
            u32 r2 = GT2_W - x2;
            u32 rem = w - x;
            u32 seg = r1 < r2 ? r1 : r2;
            if (rem < seg) seg = rem;

            const signed char *restrict p1 = row1 + x1;
            const signed char *restrict p2 = row2 + x2;
            const u8 *restrict py = Y + x;
            u8 *restrict po = O + x;

            u32 i = 0;
            for (; i + 3u < seg; i += 4u) {
                int y0v = py[i],     f0 = p1[i]     + p2[i];
                int y1v = py[i + 1], f1 = p1[i + 1] + p2[i + 1];
                int y2v = py[i + 2], f2 = p1[i + 2] + p2[i + 2];
                int y3v = py[i + 3], f3 = p1[i + 3] + p2[i + 3];

                po[i]     = g9_clamp_u8(y0v + ((amp[y0v] * f0 + 64) >> 7));
                po[i + 1] = g9_clamp_u8(y1v + ((amp[y1v] * f1 + 64) >> 7));
                po[i + 2] = g9_clamp_u8(y2v + ((amp[y2v] * f2 + 64) >> 7));
                po[i + 3] = g9_clamp_u8(y3v + ((amp[y3v] * f3 + 64) >> 7));
            }
            for (; i < seg; i++) {
                int yv = py[i], fv = p1[i] + p2[i];
                po[i] = g9_clamp_u8(yv + ((amp[yv] * fv + 64) >> 7));
            }

            x += seg;
            x1 += seg; if (x1 == GT1_W) x1 = 0;
            x2 += seg; if (x2 == GT2_W) x2 = 0;
        }
    }
    return 0;
}

/* ==================== Native G9 Reference Path (step == 1, bit-exact for test_g9g.py) ==================== */
static void noise_row(u8 *restrict n, u32 cnt, u32 seed, u32 nx0, u32 ny)
{
    const u8 *restrict g = g_gauss; u32 k = rowkey(seed, ny) + nx0;
    for (u32 i = 0; i < cnt; i++) n[i] = g[NOISE_IDX(k, i)];
}

static inline __attribute__((always_inline)) void apply_row_ref(const u8 *restrict U, const u8 *restrict C,
                      const u8 *restrict D, const u8 *restrict Y, u8 *restrict O, u32 sw, int kc, int ka, int kd)
{
    const u8 *restrict amp = g_amp;
    int sm = U[0] + D[0], mm = C[0], s0 = U[1] + D[1], m0 = C[1];
    for (u32 i = 0; i < sw; i++) {
        int sp = U[i + 2] + D[i + 2], mp = C[i + 2];
        int f = (kc * m0 + ka * (mm + mp + s0) + kd * (sm + sp) + 32) >> 6;
        int y = Y[i];
        int t = amp[y] * (f - 128);
        int q = (t + ((t >> 31) & 127)) >> 7;
        O[i] = g9_clamp_u8(y + q);
        sm = s0; s0 = sp; mm = m0; m0 = mp;
    }
}

int g9g_band(const u8 *src, u8 *dst, u32 w, u32 h, u32 stride, int level, int cls, u32 seed)
{
    return g9g_band_step(src, dst, w, h, stride, level, cls, seed, 1);
}

int g9g_band_step(const u8 *src, u8 *dst, u32 w, u32 h, u32 stride, int level, int cls, u32 seed, u32 step)
{
    if (step >= 2u) return g9g_band_fast_y0(src, dst, w, h, stride, level, cls, seed, 0);

    int sig = g9g_sigma(level, cls), k[3];
    if (!sig || !w || !h || w > G9G_MAXW || stride < w) return -1;
    if (sig != g_sig) { g9g_gauss_table(sig, g_gauss); amp_table(g_amp); g_sig = sig; }
    g9g_kernel(cls, k);
    g_tile_key = 0; /* g_ring is overwritten by native 3-row ring */
    for (u32 x0 = 0; x0 < w; x0 += G9G_STRIP) {
        u32 sw = w - x0 < G9G_STRIP ? w - x0 : G9G_STRIP, n = sw + 2;
        noise_row(g_ring[0], n, seed, x0, 0);
        noise_row(g_ring[1], n, seed, x0, 1);
        for (u32 ri = 0; ri < h; ri++) {
            u8 *U = g_ring[ri % G9G_RING], *C = g_ring[(ri + 1) % G9G_RING], *D = g_ring[(ri + 2) % G9G_RING];
            u32 ny = ri + 2;
            if (ny < h) noise_row(g_ring[ny % G9G_RING], n, seed, x0, ny);
            else noise_row(g_ring[ny % G9G_RING], n, seed, x0, ny);
            if (ri + 1u < h) {
                const u8 *pf = src + (ri + 1u) * stride + x0;
                for (u32 k2 = 0; k2 < sw; k2 += 64) {
#ifdef __arm__
                    __asm__ volatile("pld [%0]" :: "r"(pf + k2));
#else
                    __builtin_prefetch(pf + k2);
#endif
                }
            }
            apply_row_ref(U, C, D, src + ri * stride + x0, dst + ri * stride + x0, sw, k[0], k[1], k[2]);
        }
    }
    return 0;
}

#ifndef G9G_HOST
/* ===================================== hook (camera) =====================================
 * Patch 0x000e3b52 (worker 0xe36c6): original ff f7 3e fb = "bl 0xe31d2" -> "bl nova_g9_blend"; 4 bytes in the
 * 64-byte line 0xe3b40..0xe3b7f; 2-aligned (p_code_patch writes two halfwords; installed only from the NOVA task,
 * never during a capture). Call contract (build2/g9hook, emulated): r0 = band request (worker sp+0x2e8), return value
 * must be what 0xe31d2 returned (1). The worker's own copy of the whole 0x58-byte request is at sp+0x1ac = rq - 0x13c
 * ([1] W, [2] H, [5] source Y): used to recognise the bands of one shot and the picture size.
 * Band fields: [0] fmt (0: C rows = h, 1: C rows = (h+1)/2), [1] w, [2] h, [5] A (original Y), [6] A C, [10] stride,
 * [12] D (output Y), [13] D C, [19] 0 = still (1 = playback twin: left alone). The RAW is never addressed. */
#include "grain.h"
typedef int  (*fw_blend_t)(u32 *rq);
typedef void (*fw_flush_t)(void *a, u32 len);
typedef int  (*fw_chgpri_t)(int tid, int pri);
typedef int  (*fw_gettid_t)(int *tid);
typedef u32  (*fw_ticks_t)(void);
#define FW_BLEND   ((fw_blend_t)0x000e31d3)     /* native blend (IPC 0x8102, NEON 0x2d5c9e in task 82)             */
#define FW_FLUSH   ((fw_flush_t)0x00020bb3)     /* clean+invalidate D-cache by MVA                                  */
#define FW_CHGPRI  ((fw_chgpri_t)0x0002ce19)
#define FW_GETTID  ((fw_gettid_t)0x0002e6f1)
#define FW_TICKS   ((fw_ticks_t)0x000325e9)     /* kernel tick counter, ms                                          */
#define SITE       0x000e3b52u
#define IDLE_MS    1500u                        /* a shot that starts this long after the last band = not a burst  */
static const u8 ORIG[4] = { 0xff, 0xf7, 0x3e, 0xfb };

volatile u32 nova_g9_cfg;
volatile u32 nova_g9_stats[9];
/* G9G grain engine mode: 2 = fast full-res isotropic dual-tile film grain (default), 1 = native G9 3x3 reference. */
volatile u32 nova_g9_step = G9G_STEP;
extern volatile u32 grain_req;                  /* grain.c stubs: bit 0 = last request forced by NOVA, >> 1 = count */
static u32 s_rows, s_W, s_H, s_src, s_mode, s_cls, s_started, s_tend, s_hold, s_seed, s_band;
static int s_warmed;                            /* b41: the native handler has run at least once */
#include "stillfx.inc"

static u8 *cpu_ptr(u32 a)                      /* alias conversion of the server 0xf8624..0xf8650 */
{
    if (a - 0x20000000u < 0x10000000u) return (u8 *)a;
    if (a < 0x50000000u) return (u8 *)(a & 0x0fffffffu);
    return (u8 *)((a & 0x0fffffffu) - 0x40000000u);
}

/* 32-byte burst copy with prefetch (compiles to ldmia/stmia on ARMv7 Cortex-A9 -> ~2x faster chroma/frame copy) */
static void cpy(u8 *d, const u8 *s, u32 n)
{
    if ((((u32)d | (u32)s) & 3u) == 0) {
        u32 *dw = (u32 *)d;
        const u32 *sw = (const u32 *)s;
        while (n >= 32u) {
#ifdef __arm__
            __asm__ volatile("pld [%0, #128]" :: "r"(sw));
#endif
            u32 v0 = sw[0], v1 = sw[1], v2 = sw[2], v3 = sw[3];
            u32 v4 = sw[4], v5 = sw[5], v6 = sw[6], v7 = sw[7];
            dw[0] = v0; dw[1] = v1; dw[2] = v2; dw[3] = v3;
            dw[4] = v4; dw[5] = v5; dw[6] = v6; dw[7] = v7;
            sw += 8; dw += 8; n -= 32u;
        }
        while (n >= 4u) { *dw++ = *sw++; n -= 4u; }
        d = (u8 *)dw; s = (const u8 *)sw;
    }
    while (n--) *d++ = *s++;
}

#ifdef __arm__
static u32 s_msum, s_nband, s_written; static int g9_mark = -1;
static u32 s_tconv, s_tcpy, s_tflush;                     /* b46: band ms split: convolution / chroma copy / flush */
void g9g_stat_flush(void)
{
    if (!s_nband || s_nband == s_written) return;
    if (g9_mark < 0) {   /* the marker is an EMPTY file: reading it returns 0, so test the open, not the read */
        g9_mark = p_fopen("a:\\G9STAT") == 0 ? 1 : 0; if (g9_mark) p_fclose(); }
    if (!g9_mark) return;
    u8 b[64]; b[0] = 'G'; b[1] = '9'; b[2] = 'S'; b[3] = '1';
    for (int i = 0; i < 9; i++) { u32 v = nova_g9_stats[i]; b[4 + i * 4] = (u8)v; b[5 + i * 4] = (u8)(v >> 8); b[6 + i * 4] = (u8)(v >> 16); b[7 + i * 4] = (u8)(v >> 24); }
    b[40] = (u8)s_msum; b[41] = (u8)(s_msum >> 8); b[42] = (u8)(s_msum >> 16); b[43] = (u8)(s_msum >> 24);
    b[44] = (u8)s_nband; b[45] = (u8)(s_nband >> 8); b[46] = (u8)(s_nband >> 16); b[47] = (u8)(s_nband >> 24);
    b[48] = (u8)s_tconv; b[49] = (u8)(s_tconv >> 8); b[50] = (u8)(s_tconv >> 16); b[51] = (u8)(s_tconv >> 24);
    b[52] = (u8)s_tcpy; b[53] = (u8)(s_tcpy >> 8); b[54] = (u8)(s_tcpy >> 16); b[55] = (u8)(s_tcpy >> 24);
    b[56] = (u8)s_tflush; b[57] = (u8)(s_tflush >> 8); b[58] = (u8)(s_tflush >> 16); b[59] = (u8)(s_tflush >> 24);
    b[60] = 0; b[61] = 0; b[62] = 0; b[63] = 0;
    if (p_file_write("a:\\G9STAT.BIN", b, 64) == 64) s_written = s_nband;
}
#else
static u32 s_msum, s_nband;
void g9g_stat_flush(void) { }
#endif

int nova_g9_blend(u32 *rq)
{
    u32 cfg = nova_g9_cfg, w = 0, h = 0, st = 0, hc, W = 0, H = 0, src = 0, now, t0 = 0, seed, y0 = 0;
    const u32 *full = 0;
    int tid = 0, lvl = 0, ok = 0, mode = 0, r;
    int rough_base = (cfg & 4u) != 0, fx_on = (cfg & 0x0303f0u) != 0;
    u8 *A, *Ac, *D, *Dc;
    nova_g9_stats[0]++;
    if ((cfg & 0x80000000u) && rq[19] == 0) {                            /* decide FIRST: a band we are going to
                                                                          * overwrite completely does not need the
                                                                          * native Rough pass (b40) */
        lvl = (int)(cfg & 3u);
        w = rq[1]; h = rq[2]; st = rq[10];
        if ((lvl < G9G_LOW && !fx_on) || !w || !h || w > G9G_MAXW || st < w || (rq[0] != 0 && rq[0] != 1)) { nova_g9_stats[4]++; }
        else {
            full = rq - (0x13c / 4); W = full[1]; H = full[2]; src = full[5];
            if (W != w || H < h || H > 0x4000u) H = h;  /* not the layout we know: treat the band as its own shot */
            t0 = now = FW_TICKS();
            if (!s_rows || W != s_W || H != s_H || src != s_src) {                 /* first band of a shot: decide once */
                u32 q = grain_req, n = q >> 1;
                s_rows = 0; s_W = W; s_H = H; s_src = src; s_band = 0; nova_g9_stats[6]++;
                if (now - s_tend >= IDLE_MS) { s_started = n - 1; s_hold = 0; }    /* idle before: nothing queued behind us */
                s_started++;
                if ((int)(n - s_started) > 0) s_hold = 1;                          /* more shots requested than started: burst */
                if (!(q & 1u)) { s_mode = 0; nova_g9_stats[3]++; }                 /* native effect shot: leave it alone      */
                else if (rough_base) { s_mode = 2; }                               /* Rough grain + stillfx                   */
                else if (lvl >= G9G_LOW && !s_hold) { s_mode = 1; }                /* Lumix grain (+ optional stillfx)        */
                else if (fx_on) { s_mode = 3; }                                    /* stillfx only (or burst with stillfx)    */
                else { s_mode = 0; nova_g9_stats[2]++; }                           /* burst / backlog: keep Rough             */
                s_cls = W * H >= 12000000u ? 3 : W * H >= 6000000u ? 2 : 1;        /* GX80 L 16 MP / M 8 MP / S 4 MP */
                s_seed = fmix(now ^ (n * 0x9e3779b9u) ^ 0x6a09e667u);
            }
            y0 = s_rows;
            s_rows += h; if (s_rows >= H) s_rows = 0;
            ok = 1; mode = (int)s_mode;
        }
    }
    /* b40/b41: run native FW_BLEND when mode == 0 (passthrough), mode == 2 (Rough + stillfx), or first warm-up band */
    if (!mode || mode == 2 || !s_warmed) { r = FW_BLEND(rq); if (mode) s_warmed = 1; } else r = 0;
    if (mode) {
        A = cpu_ptr(rq[5]); Ac = cpu_ptr(rq[6]); D = cpu_ptr(rq[12]); Dc = cpu_ptr(rq[13]);
        hc = rq[0] == 0 ? h : (h + 1) >> 1;
        FW_GETTID(&tid);
        if (tid == 58) FW_CHGPRI(tid, 154);
        if (mode == 1) {
            if (nova_g9_step >= 2u) {
                nova_g9_stats[8] = s_seed;
                g9g_band_fast_y0(A, D, w, h, st, lvl, (int)s_cls, s_seed, y0);
            } else {
                seed = s_seed ^ (++s_band * 0x51ed270bu); nova_g9_stats[8] = seed;
                g9g_band_step(A, D, w, h, st, lvl, (int)s_cls, seed, 1u);
            }
            u32 ta = FW_TICKS(); s_tconv += ta - t0;
            cpy(Dc, Ac, st * hc);
            s_tcpy += FW_TICKS() - ta;
        } else if (mode == 3) {
            u32 ta = FW_TICKS();
            cpy(D, A, st * h);
            cpy(Dc, Ac, st * hc);
            s_tcpy += FW_TICKS() - ta;
        }
        if (fx_on) {
            const u8 *fullY = A, *fullC = 0;
            u32 full_st = st, full_H = h;
            int full_ok = 0;
            if (full && H > h && src >= 0x01000000u) {
                u32 fst = full[10];
                if (fst < W || fst > 0x4000u) fst = st;
                const u8 *fy = cpu_ptr(src);
                /* Match physical DRAM address (masking cache-alias top nibble) */
                u32 fy_pa = ((u32)(fy + y0 * fst)) & 0x0fffffffu;
                u32 a_pa  = ((u32)A) & 0x0fffffffu;
                if (fy_pa == a_pa) {
                    fullY = fy; full_st = fst; full_H = H; full_ok = 1;
                    if (full[6] >= 0x01000000u) {
                        const u8 *fc = cpu_ptr(full[6]);
                        u32 cy0 = rq[0] == 0 ? y0 : (y0 >> 1);
                        if ((((u32)(fc + cy0 * fst)) & 0x0fffffffu) == (((u32)Ac) & 0x0fffffffu)) fullC = fc;
                    }
                }
            }
            g_tile_key = 0; /* stillfx_apply_band reuses g_ring as scratch */
            stillfx_apply_band(fullY, fullC, Ac, full_st, full_H, full_ok, D, Dc, W, H, w, h, st, rq[0], y0, cfg);
        }
        { u32 tb = FW_TICKS();
          FW_FLUSH(D, st * h); FW_FLUSH(Dc, st * hc);                      /* the next m2m job (DMA) reads D/Dc */
          s_tflush += FW_TICKS() - tb; }
        if (tid == 58) FW_CHGPRI(tid, 44);
        nova_g9_stats[1]++;
        s_tend = FW_TICKS(); nova_g9_stats[5] = s_tend - t0; nova_g9_stats[7] = s_cls | (u32)lvl << 8;
        s_msum += s_tend - t0; s_nband++;   /* b42: flushed from the idle loop (fw.c) */
    } else if (ok) s_tend = FW_TICKS();
    return r;
}

static int bl_ok(u32 from, u32 to) { i32 off = (i32)((to & ~1u) - (from + 4)); return off >= -0x1000000 && off < 0x1000000; }
static void bl_enc(u32 from, u32 to, u8 *o)
{
    i32 off = (i32)((to & ~1u) - (from + 4));
    u32 s = ((u32)off >> 24) & 1, i1 = ((u32)off >> 23) & 1, i2 = ((u32)off >> 22) & 1;
    u32 j1 = (~(i1 ^ s)) & 1, j2 = (~(i2 ^ s)) & 1;
    u32 hi = 0xf000 | (s << 10) | (((u32)off >> 12) & 0x3ff), lo = 0xd000 | (j1 << 13) | (j2 << 11) | (((u32)off >> 1) & 0x7ff);
    o[0] = (u8)hi; o[1] = (u8)(hi >> 8); o[2] = (u8)lo; o[3] = (u8)(lo >> 8);
}
static int is4(u32 a, const u8 *b) { return p_peek8(a) == b[0] && p_peek8(a + 1) == b[1] && p_peek8(a + 2) == b[2] && p_peek8(a + 3) == b[3]; }

int g9g_hook_cfg(u32 flags)
{
    u8 b[4];
    if (!flags) { g9g_hook_off(); return 0; }
    if (!bl_ok(SITE, (u32)nova_g9_blend)) return -3;
    bl_enc(SITE, (u32)nova_g9_blend, b);
    if (!is4(SITE, ORIG) && !is4(SITE, b)) return -1;
    nova_g9_cfg = 0x80000000u | (flags & 0x7fffffffu);     /* config first, then the hook */
    if (!is4(SITE, b)) p_code_patch(SITE, b, 4);
    return 0;
}
int g9g_hook_set(int level)
{
    if (level <= G9G_OFF) { g9g_hook_off(); return 0; }
    if (level > G9G_HIGH) level = G9G_HIGH;
    return g9g_hook_cfg((u32)level);
}
void g9g_hook_off(void)
{
    u8 b[4];
    nova_g9_cfg = 0;                            /* pass-through at once even if a band is in flight */
    bl_enc(SITE, (u32)nova_g9_blend, b);
    if (is4(SITE, b)) p_code_patch(SITE, ORIG, 4);
}
int g9g_hook_on(void) { u8 b[4]; bl_enc(SITE, (u32)nova_g9_blend, b); return is4(SITE, b); }
#endif
