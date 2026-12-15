/* g9grain.c - G9G: see g9grain.h.  G9 v2.7 sources (map/g9-reference.md §3):
 *   sigma table 0x0641222c (emulated, field 0x081c40cc); Gaussian table 0x06411ec0 (64 KiB of Box-Muller samples,
 *   srand(clock)); noise plane (w+6)x(h+6) of random table entries; grain-size kernel 0x0641241a -> 25 x s16 at
 *   0x084894e4, applied by an image-processor m2m job; amplitude table + apply 0x06411c48 (knots 64,68,115,100,64).
 * Kernel: emulated in build3 (tmp/build3/grain/tmp/g9kern.py, real G9 code): classes 0..3 (taps 52,7,-1)
 *   -> [1 5 1; 5 40 5; 1 5 1], class 4 (44,9,1) -> [1 6 1; 6 36 6; 1 6 1], class 5 (40,11,1) -> [2 6 2; 6 32 6; 2 6 2]:
 *   a 3x3 kernel, sum 64 (the outer ring of the 5x5 rounds to 0). The m2m job's rounding is not known: we use
 *   (sum + 32) >> 6 (no clamp needed, all weights >= 0).
 * Differences from the G9 (documented, not bit-exact by nature: the G9 seeds from the clock): the Gaussian source is a
 *   1024-entry table of exact normal quantiles (s.d. sigma, truncated like the G9: floor(128 + sigma*g), clamp 0..255)
 *   indexed by a counter hash of (seed, x, y) instead of 65536 random Box-Muller samples indexed by rand().
 * Everything after the noise source (kernel, amplitude table, apply) is the G9's arithmetic exactly. */
#include "g9grain.h"
#include "g9grain_q.inc"

static const u8 SIGMA[6][3] = { {  8, 12,  16 }, { 16, 36,  56 }, { 18, 38,  58 },
                                { 20, 40,  60 }, { 28, 57,  84 }, { 40, 80, 120 } };
static const u8 KERN[6][3] = { { 40, 5, 1 }, { 40, 5, 1 }, { 40, 5, 1 }, { 40, 5, 1 }, { 36, 6, 1 }, { 32, 6, 2 } };
static const u8 KNOTS[5] = { 64, 68, 115, 100, 64 };

int g9g_sigma(int level, int cls)
{
    if (level < G9G_LOW || level > G9G_HIGH || cls < 0 || cls > 5) return 0;
    return SIGMA[cls][level - 1];
}
void g9g_kernel(int cls, int k[3]) { if (cls < 0 || cls > 5) cls = 3; k[0] = KERN[cls][0]; k[1] = KERN[cls][1]; k[2] = KERN[cls][2]; }

/* work memory: static, ~8.3 KiB */
/* b48: a step > 1 skips image rows, but the 3x3 window still needs every row, so the ring must hold
 * step + 2 rows (ri .. ri+step+1). With 3 rows a step of 3 made every sample read the same buffer
 * (black stripes); a step of 2 quietly used the wrong rows (random grain hid it). */
/* G9G grain resolution step: 1 = native (finest, slowest), 2 = half, 4 = quarter. step > 1 evaluates only every
 * step-th pixel and replicates it to a step x step block (slightly coarser grain, same strength). Set at build
 * time; nova_g9_step can be changed at run time up to G9G_STEP. */
#ifndef G9G_STEP
#define G9G_STEP 2u
#endif
#define G9G_RING (G9G_STEP + 2)
static u8 g_ring[G9G_RING][G9G_STRIP + 4] __attribute__((aligned(8)));
static u8 g_gauss[1024] __attribute__((aligned(8)));
static u8 g_amp[256];
static int g_sig = -1;
u32 g9g_work_bytes(void) { return sizeof g_ring + sizeof g_gauss + sizeof g_amp; }

static inline u32 fmix(u32 v) { v ^= v >> 16; v *= 0x85ebca6bu; v ^= v >> 13; v *= 0xc2b2ae35u; v ^= v >> 16; return v; }
static inline u32 rowkey(u32 seed, u32 ny) { return fmix(seed ^ (ny * 0x9e3779b9u)); }
#define NOISE_IDX(k, nx) ({ u32 v_ = ((nx) + (k)) * 0x85ebca6bu; v_ ^= v_ >> 13; v_ *= 0xc2b2ae35u; v_ >> 22; })
u32 g9g_noise_index(u32 seed, u32 nx, u32 ny) { u32 k = rowkey(seed, ny); return NOISE_IDX(k, nx); }

void g9g_gauss_table(int sigma, u8 *t)
{
    for (int i = 0; i < 1024; i++) {
        int v = 128 + ((sigma * (int)G9G_Q[i]) >> 10);
        t[i] = (u8)(v < 0 ? 0 : v > 255 ? 255 : v);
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

/* one noise row of the strip: n[i] = noise at noise column nx0 + i, i = 0..n-1. */
static void noise_row(u8 *restrict n, u32 cnt, u32 seed, u32 nx0, u32 ny)
{
    const u8 *restrict g = g_gauss; u32 k = rowkey(seed, ny) + nx0;
    for (u32 i = 0; i < cnt; i++) n[i] = g[NOISE_IDX(k, i)];
}

/* filter rows U/C/D (noise columns 0..sw+1) with the kernel and add to sw luma pixels.
 * T[n][y] - 128 = trunc(A(y) * (n - 128) / 128) (|.| <= 115, so the G9's table clamp never acts).
 * step > 1: the full-resolution grain is still computed (kernel/amplitude identical to native), but only every
 * step-th pixel's grain is evaluated; each value is replicated to `step` output pixels (coarse block grain).
 * This is exactly the native arithmetic at a sparser sample grid -- grain strength is unchanged. */
static inline __attribute__((always_inline)) void apply_row(const u8 *restrict U, const u8 *restrict C, const u8 *restrict D,
                      const u8 *restrict Y, u8 *restrict O, u32 sw, int kc, int ka, int kd, u32 step)
{
    const u8 *restrict amp = g_amp;
    int sm = U[0] + D[0], mm = C[0], s0 = U[1] + D[1], m0 = C[1];
    for (u32 i = 0, o = 0; i < sw; i += step, o += step) {
        int sp = U[i + 2] + D[i + 2], mp = C[i + 2];
        int f = (kc * m0 + ka * (mm + mp + s0) + kd * (sm + sp) + 32) >> 6;
        int y = Y[i];
        int t = amp[y] * (f - 128);
        int q = (t + ((t >> 31) & 127)) >> 7;
        int v = y + q;
        u8 gv = (u8)(v < 0 ? 0 : v > 255 ? 255 : v);
        u32 run = o + step <= sw ? step : sw - o;           /* clamp the last partial block */
        if (step == 2 && run == 2) *(u16 *)(O + o) = (u16)(gv * 0x0101u);   /* b45: one 16-bit store, the pointer
                                                                             * is 2-aligned (stride and x0 are even) */
        else for (u32 j = 0; j < run; j++) O[o + j] = gv;
        /* b45: jump the window straight to the next sample instead of walking it one column at a time -- the loop
         * was doing step reads of U, D and C per sample to arrive at the same four values. */
        sm = U[i + step] + D[i + step]; s0 = U[i + step + 1] + D[i + step + 1];
        mm = C[i + step]; m0 = C[i + step + 1];
    }
}

int g9g_band(const u8 *src, u8 *dst, u32 w, u32 h, u32 stride, int level, int cls, u32 seed)
{
    return g9g_band_step(src, dst, w, h, stride, level, cls, seed, 1);
}

int g9g_band_step(const u8 *src, u8 *dst, u32 w, u32 h, u32 stride, int level, int cls, u32 seed, u32 step)
{
    int sig = g9g_sigma(level, cls), k[3];
    if (!sig || !w || !h || w > G9G_MAXW || stride < w) return -1;
    if (step < 1 || step > 8) step = 1;
    if (step > G9G_RING - 2) step = G9G_RING - 2;   /* b48: the ring is sized for G9G_STEP */
    if (sig != g_sig) { g9g_gauss_table(sig, g_gauss); amp_table(g_amp); g_sig = sig; }
    g9g_kernel(cls, k);
    for (u32 x0 = 0; x0 < w; x0 += G9G_STRIP) {
        u32 sw = w - x0 < G9G_STRIP ? w - x0 : G9G_STRIP, n = sw + 2;
        /* full-resolution noise rows (native G9): the 3-row ring holds the rows y, y+1, y+2 of the *image*.
         * ri = the image row we are computing (0, step, 2*step, ...); the ring index is ri, not y. */
        noise_row(g_ring[0], n, seed, x0, 0);
        noise_row(g_ring[1], n, seed, x0, 1);
        u32 ri = 0;
        while (ri < h) {
            u8 *U = g_ring[ri % G9G_RING], *C = g_ring[(ri + 1) % G9G_RING], *D = g_ring[(ri + 2) % G9G_RING];
            for (u32 dy = 0; dy < step; dy++) {           /* b48: every row the window will need */
                u32 ny = ri + 2 + dy;
                if (ny < h) noise_row(g_ring[ny % G9G_RING], n, seed, x0, ny);
            }
            /* b47: A and D are 7.9 MB each, so every sample of every row is a DRAM miss unless the line is already
             * on its way. Pull the next sample row in while this one is being computed. */
            { const u8 *pf = src + (ri + step) * stride + x0;
              for (u32 k2 = 0; k2 < sw; k2 += 64) __asm__ volatile("pld [%0]" :: "r"(pf + k2)); }
            apply_row(U, C, D, src + ri * stride + x0, dst + ri * stride + x0, sw, k[0], k[1], k[2], step);
            /* replicate the computed grain row to the (step - 1) rows below (block grain, no recompute) */
            u32 run = ri + step <= h ? step : h - ri;
            for (u32 dy = 1; dy < run; dy++) {
                const u8 *srow = dst + ri * stride + x0;
                u8 *drow = dst + (ri + dy) * stride + x0;
                for (u32 i = 0; i < sw; i++) drow[i] = srow[i];
            }
            ri += step;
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
/* G9G grain resolution step: 1 = native (finest, slowest), 2 = half (4x faster), 4 = quarter (16x faster).
 * step > 1 makes the grain slightly coarser/blockier (still authentic film grain). Tunable without a menu;
 * set G9G_STEP at build time or edit the default here. */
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
static void cpy(u8 *d, const u8 *s, u32 n)
{
    if ((((u32)d | (u32)s | n) & 3u) == 0) { u32 *dw = (u32 *)d; const u32 *sw = (const u32 *)s; n >>= 2; while (n--) *dw++ = *sw++; }
    else while (n--) *d++ = *s++;
}

#ifdef __arm__
static u32 s_msum, s_nband, s_written; static int g9_mark = -1;
static u32 s_tconv, s_tcpy, s_tflush;                     /* b46: band ms split: convolution / chroma copy / flush */   /* b42: G9STAT diagnostics (a:\\G9STAT marker) */
/* Called from NOVA's idle loop, not from the grain path: while a photo is being written the file system reports the
 * card as busy and refuses every open, which is exactly when the grain runs. */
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
            seed = s_seed ^ (++s_band * 0x51ed270bu); nova_g9_stats[8] = seed;
            g9g_band_step(A, D, w, h, st, lvl, (int)s_cls, seed, nova_g9_step);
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
            const u8 *fullY = A;
            u32 full_st = st, full_H = h;
            if (full && H > h && src >= 0x01000000u) {
                u32 fst = full[3];
                if (fst >= W && fst <= 0x4000u) { fullY = cpu_ptr(src); full_st = fst; full_H = H; }
            }
            stillfx_apply_band(fullY, full_st, full_H, src ? src : rq[5], D, Dc, W, H, w, h, st, rq[0], y0, cfg);
        }
        { u32 tb = FW_TICKS();
          FW_FLUSH(D, st * h); FW_FLUSH(Dc, st * hc);                      /* the next m2m job (DMA) reads D/Dc */
          if (mode != 2) { FW_FLUSH(A, st * h); FW_FLUSH(Ac, st * hc); }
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
