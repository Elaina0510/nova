/* stillfx.inc - Static-photo YUV band post-processing (Dual-Scale Optical IIR Bloom/Halation + Film Borders + Quartz Date Stamp).
 * Included by g9grain.c (runs in worker 0xe36c6 on full-res JPEG bands before encode; RAW untouched).
 *
 * Hardware buffer format (verified from native NEON blend 0x2d5c9e / 0x2d5d4a):
 *   - Luma plane (A / D):    UNSIGNED u8 (0..255)
 *   - Chroma plane (Ac / Dc): SIGNED  s8 (-128..+127, 0 = neutral gray! NOT 128), interleaved [Cb, Cr]
 *
 * Memory: ZERO extra static BSS for glow! Reuses g9grain.c's g_ring (9,616 B, idle after g9g_band_step).
 *
 * Bitfield packed into nova_g9_cfg (see g9grain.h):
 *   bit 31:     hook enabled
 *   bits 0..1:  Lumix grain level (0 = off, 1..3 = low..high)
 *   bit 2:      rough_base (1 = run native Rough grain first, then overlay stillfx)
 *   bits 4..7:  border mode (0 off, 1 white, 2 black, 3 2.39:1, 4 XPan 65:24, 5 35mm film, 6 follow guide)
 *   bits 8..9:  date mode (0 off, 1 'YY MM DD, 2 YYYY.MM.DD, 3 MM DD 'YY)
 *   bits 10..11: date style (0 amber glow, 1 warm white, 2 red glow)
 *   bits 12..15: guide index (0..8, used when border == 6)
 *   bits 16..17: glow mode (0 off, 1 Black Mist, 2 Halation, 3 Mist + Halation)
 *   bits 18..19: glow strength (0 Low, 1 Standard, 2 High) */

typedef signed char s8;

volatile u32 nova_rtc_ymd = 20261215u;   /* updated every ~1 s by NOVA task (feat_tick) */

#define SFX_MAXGW  300u                  /* G9G_MAXW (4800) / 16 (or <=2400 / 8) */
#define SFX_CH_H   9u                    /* Halation: 2 planes x 9 rows x 300 = 5,400 B (8 active + 1 overlap) */
#define SFX_CH_M   18u                   /* Black Mist: 1 scalar plane x 18 rows x 300 = 5,400 B (17 active + 1 overlap) */
#define SFX_WARM   14                    /* vertical IIR warm-up cells (~224 px on 16MP -> seamless bands) */
#define SFX_SCRATCH_BYTES (2u * SFX_CH_H * SFX_MAXGW + 5u * SFX_MAXGW * 2u + 3u * SFX_MAXGW)
_Static_assert(sizeof(g_ring) >= SFX_SCRATCH_BYTES, "g_ring too small for dual-scale optical glow");

static inline u8 clamp_u8(int v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (u8)v;
}

static inline u8 clamp_s8(int v)
{
    if (v < -127) v = -127;
    if (v > 127) v = 127;
    return (u8)(s8)v;
}

static inline void sfx_yuv_to_rgb(int y, int cb, int cr, int *r, int *g, int *b)
{
    int rv = y + ((359 * cr + 128) >> 8);
    int gv = y - ((88 * cb + 183 * cr + 128) >> 8);
    int bv = y + ((454 * cb + 128) >> 8);
    *r = rv < 0 ? 0 : rv > 255 ? 255 : rv;
    *g = gv < 0 ? 0 : gv > 255 ? 255 : gv;
    *b = bv < 0 ? 0 : bv > 255 ? 255 : bv;
}

static inline void sfx_rgb_to_yuv(int r, int g, int b, u8 *y, u8 *cb, u8 *cr)
{
    *y  = clamp_u8((77 * r + 150 * g + 29 * b + 128) >> 8);
    *cb = clamp_s8((-43 * r - 85 * g + 128 * b + 128) >> 8);
    *cr = clamp_s8((128 * r - 107 * g - 21 * b + 128) >> 8);
}

typedef struct {
    const u8 *srcY;
    const u8 *srcC;      /* full-frame chroma if valid, else 0 (falls back to bandC inside [bandY0..bandY0+bandH)) */
    const u8 *bandC;
    u32 W, srcH, srcSt, srcHc, bandY0, bandH, bandSt, bandHc, fmt;
    u32 csh, cell, gw, srcGh;
    u8  *h_raw, *h_in, *h_out;
    u16 *h_fwd, *v_fwd_in, *v_fwd_out, *v_bwd_in, *v_bwd_out;
} sfx_gctx;

/* Sample chroma safely for a given image coordinate (sx, sy) */
static inline void sfx_sample_c(const sfx_gctx *c, u32 sx, u32 sy, int *cb, int *cr)
{
    u32 cx = sx & ~1u;
    if (cx + 1u >= c->W) cx = (c->W >= 2u) ? ((c->W - 2u) & ~1u) : 0u;
    if (c->srcC) {
        u32 cy = c->fmt == 0 ? sy : (sy >> 1);
        if (cy >= c->srcHc) cy = c->srcHc - 1u;
        const u8 *row = c->srcC + cy * c->srcSt;
        *cb = (s8)row[cx]; *cr = (s8)row[cx + 1u];
    } else if (c->bandC && sy >= c->bandY0 && sy < c->bandY0 + c->bandH) {
        u32 ly = sy - c->bandY0;
        u32 cy = c->fmt == 0 ? ly : (ly >> 1);
        if (cy >= c->bandHc) cy = c->bandHc - 1u;
        const u8 *row = c->bandC + cy * c->bandSt;
        *cb = (s8)row[cx]; *cr = (s8)row[cx + 1u];
    } else {
        *cb = 0; *cr = 0;
    }
}

/* Extract 1 grid row of highlight energy:
 * ch_mode 0/1/2 = Black Pro-Mist RGB (max(R,G,B) soft-knee, hue-preserving)
 * ch_mode 3     = Film Halation excitation (0.65*R + 0.35*Y, red-emulsion weighted)
 * ch_mode 4     = Unified scalar Black Pro-Mist highlight energy */
static __attribute__((noinline)) void sfx_extract_row(const sfx_gctx *c, int gy, int ch_mode, u8 *dst)
{
    if (gy < 0) gy = 0;
    if (gy >= (int)c->srcGh) gy = (int)c->srcGh - 1;
    u32 q1 = c->cell >> 2, q3 = q1 * 3u;
    u32 sy0 = ((u32)gy << c->csh) + q1; if (sy0 >= c->srcH) sy0 = c->srcH - 1u;
    u32 sy1 = ((u32)gy << c->csh) + q3; if (sy1 >= c->srcH) sy1 = c->srcH - 1u;
    const u8 *row0 = c->srcY + sy0 * c->srcSt;
    const u8 *row1 = c->srcY + sy1 * c->srcSt;
    u32 gw = c->gw, W = c->W, csh = c->csh;

    for (u32 gx = 0; gx < gw; gx++) {
        u32 sx0 = (gx << csh) + q1; if (sx0 >= W) sx0 = W - 1u;
        u32 sx1 = (gx << csh) + q3; if (sx1 >= W) sx1 = W - 1u;
        u32 sxs[2] = { sx0, sx1 }, sys[2] = { sy0, sy1 };
        const u8 *rows[2] = { row0, row1 };
        int sum = 0, mx = 0;
        for (int iy = 0; iy < 2; iy++) {
            for (int ix = 0; ix < 2; ix++) {
                int y = rows[iy][sxs[ix]], cb, cr, r, g, b;
                sfx_sample_c(c, sxs[ix], sys[iy], &cb, &cr);
                sfx_yuv_to_rgb(y, cb, cr, &r, &g, &b);
                int e = 0;
                if (ch_mode == 4) {
                    int peak = r > g ? r : g;
                    if (b > peak) peak = b;
                    if (peak > 180) {
                        int d = peak - 180;
                        e = (d * d * 48) >> 10;
                        if (e > 255) e = 255;
                    }
                } else if (ch_mode < 3) {
                    int peak = r > g ? r : g;
                    if (b > peak) peak = b;
                    if (peak > 184) {
                        int d = peak - 184;
                        int en = (d * d * 53) >> 10;
                        if (en > 255) en = 255;
                        int comp = ch_mode == 0 ? r : (ch_mode == 1 ? g : b);
                        e = (en * comp) >> 8;
                    }
                } else {
                    int hl = (166 * r + 90 * y) >> 8;
                    if (hl > 200) {
                        int d = hl - 200;
                        e = (d * d * 88) >> 10;
                        if (e > 255) e = 255;
                    }
                }
                sum += e;
                if (e > mx) mx = e;
            }
        }
        dst[gx] = clamp_u8(((sum >> 2) + mx) >> 1);
    }
}

/* 1D symmetric causal + anti-causal exponential IIR blur (heavy-tailed optical PSF, O(1) per cell) */
static void sfx_iir_h(const u8 *src, u8 *dst, u16 *fwd, u32 gw, int alpha_q8)
{
    int s = (int)src[0] << 8;
    for (u32 x = 0; x < gw; x++) {
        s += (alpha_q8 * (((int)src[x] << 8) - s)) >> 8;
        fwd[x] = (u16)s;
    }
    s = (int)src[gw - 1u] << 8;
    for (int x = (int)gw - 1; x >= 0; x--) {
        s += (alpha_q8 * (((int)src[x] << 8) - s)) >> 8;
        int v = ((int)fwd[x] + s + 256) >> 9;
        dst[x] = clamp_u8(v);
    }
}

/* Compute dual-scale symmetric 2D exponential IIR for chunk [gy0 .. gy0 + ch - 1].
 * If out_hi == 0: combines (w_in * tight + w_out * wide) >> 8 into out_lo (used for Mist).
 * If out_hi != 0: writes tight scale to out_lo and wide scale to out_hi (used for Halation). */
static __attribute__((noinline)) void sfx_iir_chunk(const sfx_gctx *c, int gy0, int ch, int ch_mode,
                                                    int a_in, int a_out, int w_in, int w_out,
                                                    u8 *out_lo, u8 *out_hi)
{
    u32 gw = c->gw;
    int y_start = gy0 - SFX_WARM;
    if (y_start < 0) y_start = 0;
    int y_end = gy0 + ch - 1 + SFX_WARM;
    if (y_end >= (int)c->srcGh) y_end = (int)c->srcGh - 1;

    /* Forward (top-down) vertical IIR */
    for (int gy = y_start; gy < gy0 + ch; gy++) {
        sfx_extract_row(c, gy, ch_mode, c->h_raw);
        sfx_iir_h(c->h_raw, c->h_in, c->h_fwd, gw, a_in);
        sfx_iir_h(c->h_raw, c->h_out, c->h_fwd, gw, a_out);
        if (gy == y_start) {
            for (u32 x = 0; x < gw; x++) {
                c->v_fwd_in[x]  = (u16)((u32)c->h_in[x] << 8);
                c->v_fwd_out[x] = (u16)((u32)c->h_out[x] << 8);
            }
        } else {
            for (u32 x = 0; x < gw; x++) {
                int si = (int)c->v_fwd_in[x];
                int so = (int)c->v_fwd_out[x];
                si += (a_in  * (((int)c->h_in[x]  << 8) - si)) >> 8;
                so += (a_out * (((int)c->h_out[x] << 8) - so)) >> 8;
                c->v_fwd_in[x]  = (u16)si;
                c->v_fwd_out[x] = (u16)so;
            }
        }
        if (gy >= gy0) {
            u32 r = (u32)(gy - gy0);
            u8 *dlo = out_lo + r * SFX_MAXGW;
            if (out_hi) {
                u8 *dhi = out_hi + r * SFX_MAXGW;
                for (u32 x = 0; x < gw; x++) {
                    dlo[x] = (u8)((c->v_fwd_in[x]  + 256u) >> 9);
                    dhi[x] = (u8)((c->v_fwd_out[x] + 256u) >> 9);
                }
            } else {
                for (u32 x = 0; x < gw; x++) {
                    int vi = (int)(c->v_fwd_in[x]  + 128u) >> 8;
                    int vo = (int)(c->v_fwd_out[x] + 128u) >> 8;
                    int comb = (vi * w_in + vo * w_out) >> 9;   /* half weight for fwd pass */
                    dlo[x] = clamp_u8(comb);
                }
            }
        }
    }

    /* Backward (bottom-up) vertical IIR */
    for (int gy = y_end; gy >= gy0; gy--) {
        sfx_extract_row(c, gy, ch_mode, c->h_raw);
        sfx_iir_h(c->h_raw, c->h_in, c->h_fwd, gw, a_in);
        sfx_iir_h(c->h_raw, c->h_out, c->h_fwd, gw, a_out);
        if (gy == y_end) {
            for (u32 x = 0; x < gw; x++) {
                c->v_bwd_in[x]  = (u16)((u32)c->h_in[x] << 8);
                c->v_bwd_out[x] = (u16)((u32)c->h_out[x] << 8);
            }
        } else {
            for (u32 x = 0; x < gw; x++) {
                int si = (int)c->v_bwd_in[x];
                int so = (int)c->v_bwd_out[x];
                si += (a_in  * (((int)c->h_in[x]  << 8) - si)) >> 8;
                so += (a_out * (((int)c->h_out[x] << 8) - so)) >> 8;
                c->v_bwd_in[x]  = (u16)si;
                c->v_bwd_out[x] = (u16)so;
            }
        }
        if (gy < gy0 + ch) {
            u32 r = (u32)(gy - gy0);
            u8 *dlo = out_lo + r * SFX_MAXGW;
            if (out_hi) {
                u8 *dhi = out_hi + r * SFX_MAXGW;
                for (u32 x = 0; x < gw; x++) {
                    dlo[x] = clamp_u8((int)dlo[x] + (int)((c->v_bwd_in[x]  + 256u) >> 9));
                    dhi[x] = clamp_u8((int)dhi[x] + (int)((c->v_bwd_out[x] + 256u) >> 9));
                }
            } else {
                for (u32 x = 0; x < gw; x++) {
                    int vi = (int)(c->v_bwd_in[x]  + 128u) >> 8;
                    int vo = (int)(c->v_bwd_out[x] + 128u) >> 8;
                    int comb = (vi * w_in + vo * w_out) >> 9;   /* half weight for bwd pass */
                    dlo[x] = clamp_u8((int)dlo[x] + comb);
                }
            }
        }
    }
}

static inline int sfx_bilerp(const u8 *p0, const u8 *p1, u32 gx, u32 gx1, u32 fx, u32 ifx, u32 fy, u32 ify)
{
    u32 top = (u32)p0[gx] * ifx + (u32)p0[gx1] * fx;
    u32 bot = (u32)p1[gx] * ifx + (u32)p1[gx1] * fx;
    return (int)((top * ify + bot * fy + 32768u) >> 16);
}

/* Apply RGB-physical optical Black Pro-Mist or CineStill Halation over a band (zero extra BSS) */
static __attribute__((noinline)) void sfx_glow_stream(const u8 *srcY, const u8 *srcC, const u8 *bandC,
                                                      u32 srcSt, u32 srcH, u32 refY0,
                                                      u8 *D, u8 *Dc, u32 w, u32 h, u32 st, u32 fmt, u32 gmode, u32 gstr)
{
    /* Exponential IIR alphas (Q8): smaller alpha = wider optical halo radius */
    static const u8 AM_IN[3]  = { 132, 112,  94 };   /* Black Mist tight core (~0.8%..1.2% width) */
    static const u8 AM_OUT[3] = {  56,  44,  34 };   /* Black Mist wide veil (~2.5%..5.0% width) */
    static const u8 KM_IN[3]  = {  82, 130, 180 };
    static const u8 KM_OUT[3] = {  68, 112, 158 };
    static const u8 KMB_IN[3] = {  66, 106, 148 };   /* Slightly restrained when paired with Halation */
    static const u8 KMB_OUT[3]= {  54,  90, 130 };

    static const u8 AH_IN[3]  = { 145, 125, 105 };   /* Halation tight warm orange-red inner rim */
    static const u8 AH_OUT[3] = {  68,  52,  40 };   /* Halation wide deep crimson outer skirt */
    static const u8 KHR_IN[3] = { 135, 200, 255 };
    static const u8 KHG_IN[3] = {  44,  68,  94 };   /* Green leak only in tight inner rim -> orange transition */
    static const u8 KHR_OUT[3]= { 120, 180, 242 };
    static const u8 KHB_RIN[3]= { 115, 172, 228 };
    static const u8 KHB_GIN[3]= {  38,  58,  80 };
    static const u8 KHB_ROT[3]= { 102, 154, 210 };

    u32 si = gstr > 2u ? 2u : gstr;
    u32 csh = (w > 2400u) ? 4u : 3u;
    u32 cell = 1u << csh;
    u32 gw = (w + cell - 1u) >> csh;
    if (gw < 2u) return;
    if (gw > SFX_MAXGW) gw = SFX_MAXGW;

    sfx_gctx c;
    c.srcY   = srcY;
    c.srcC   = srcC;
    c.bandC  = bandC;
    c.W      = w;
    c.srcH   = srcH;
    c.srcSt  = srcSt;
    c.srcHc  = fmt == 0 ? srcH : (srcH + 1u) >> 1;
    c.bandY0 = refY0;
    c.bandH  = h;
    c.bandSt = st;
    c.bandHc = fmt == 0 ? h : (h + 1u) >> 1;
    c.fmt    = fmt;
    c.csh    = csh;
    c.cell   = cell;
    c.gw     = gw;
    c.srcGh  = (srcH + cell - 1u) >> csh;
    if (c.srcGh < 1u) c.srcGh = 1u;

    /* Partition g_ring (9,616 B) cleanly with 2-byte alignment for u16 scratch (5,400 B plane area) */
    u8 *base = &g_ring[0][0];
    u8 *p0 = base;                                   /* Halation tight: 2,700 B | Mist single: 5,400 B */
    u8 *p1 = p0 + SFX_CH_H * SFX_MAXGW;              /* Halation wide:  2,700 B */
    u16 *u16p = (u16 *)(base + 5400u);               /* aligned (5400 % 8 == 0) */
    c.v_fwd_in  = u16p;                              /*   600 B */
    c.v_fwd_out = u16p + SFX_MAXGW;                  /*   600 B */
    c.v_bwd_in  = u16p + SFX_MAXGW * 2u;             /*   600 B */
    c.v_bwd_out = u16p + SFX_MAXGW * 3u;             /*   600 B */
    c.h_fwd     = u16p + SFX_MAXGW * 4u;             /*   600 B */
    u8 *u8p     = (u8 *)(u16p + SFX_MAXGW * 5u);
    c.h_raw     = u8p;                               /*   300 B */
    c.h_in      = u8p + SFX_MAXGW;                   /*   300 B */
    c.h_out     = u8p + SFX_MAXGW * 2u;              /*   300 B -> total 9,300 B */

    u32 cmask = cell - 1u;
    u32 fshift = 8u - csh;
    u32 hc = c.bandHc;

    /* Pass 0 = CineStill Halation (runs first so bg_gate sees true dark background before Mist);
     * Pass 1 = Black Pro-Mist (single unified scalar pass -> ~4-5x faster than 3 RGB passes!) */
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 0 && gmode != 2u && gmode != 3u) continue;
        if (pass == 1 && gmode != 1u && gmode != 3u) continue;

        int km_in  = gmode == 3u ? KMB_IN[si]  : KM_IN[si];
        int km_out = gmode == 3u ? KMB_OUT[si] : KM_OUT[si];
        int khr_in = gmode == 3u ? KHB_RIN[si] : KHR_IN[si];
        int khg_in = gmode == 3u ? KHB_GIN[si] : KHG_IN[si];
        int khr_ot = gmode == 3u ? KHB_ROT[si] : KHR_OUT[si];
        u32 cur_ch = pass == 1 ? SFX_CH_M : SFX_CH_H;

        int chunk_gy = -9999;
        for (u32 ly = 0; ly < h; ly += 2u) {
            u32 gy = refY0 + ly;
            int oy = (int)(gy >> csh);
            if (oy < chunk_gy || oy >= chunk_gy + (int)(cur_ch - 1u)) {
                chunk_gy = oy;
                if (pass == 1) {
                    sfx_iir_chunk(&c, chunk_gy, (int)cur_ch, 4, AM_IN[si], AM_OUT[si], km_in, km_out, p0, 0);
                } else {
                    sfx_iir_chunk(&c, chunk_gy, (int)cur_ch, 3, AH_IN[si], AH_OUT[si], 0, 0, p0, p1);
                }
            }
            u32 ry0 = (u32)(oy - chunk_gy);
            u32 ry1 = ry0 + 1u < cur_ch ? ry0 + 1u : cur_ch - 1u;
            const u8 *r0a = p0 + ry0 * SFX_MAXGW, *r0b = p0 + ry1 * SFX_MAXGW;
            const u8 *r1a = p1 + ry0 * SFX_MAXGW, *r1b = p1 + ry1 * SFX_MAXGW;

            u32 fy = (gy & cmask) << fshift;
            u32 ify = 256u - fy;
            u8 *yrow0 = D + ly * st;
            u8 *yrow1 = (ly + 1u < h) ? (yrow0 + st) : 0;
            u32 cy0 = fmt == 0 ? ly : (ly >> 1);
            u8 *crow0 = (cy0 < hc) ? (Dc + cy0 * st) : 0;
            u8 *crow1 = (fmt == 0 && ly + 1u < hc) ? (Dc + (ly + 1u) * st) : 0;

            for (u32 gx = 0; gx < gw; gx++) {
                u32 gx1 = gx + 1u < gw ? gx + 1u : gw - 1u;
                u32 any = r0a[gx] | r0a[gx1] | r0b[gx] | r0b[gx1];
                if (pass == 0) any |= r1a[gx] | r1a[gx1] | r1b[gx] | r1b[gx1];
                if (any < 2u) continue;

                u32 x0 = gx << csh;
                u32 x1 = x0 + cell;
                if (x1 > w) x1 = w;
                for (u32 x = x0; x + 1u < x1; x += 2u) {
                    u32 fx = (x & cmask) << fshift;
                    u32 ifx = 256u - fx;

                    int a0 = sfx_bilerp(r0a, r0b, gx, gx1, fx, ifx, fy, ify);
                    int a1 = (pass == 0) ? sfx_bilerp(r1a, r1b, gx, gx1, fx, ifx, fy, ify) : 0;
                    if ((a0 | a1) < 2) continue;

                    int cb0 = crow0 ? (s8)crow0[x] : 0;
                    int cr0 = crow0 ? (s8)crow0[x + 1u] : 0;
                    int cb1 = crow1 ? (s8)crow1[x] : cb0;
                    int cr1 = crow1 ? (s8)crow1[x + 1u] : cr0;

                    if (pass == 1) {
                        /* Black Pro-Mist: warm-neutral optical Screen blend with deep-black protection */
                        int v0 = yrow0[x], v1 = yrow0[x + 1u];
                        int ya = (v0 + v1) >> 1;
                        int blk = ya < 24 ? (192 + ((ya * 171) >> 6)) : 256;
                        int m = (a0 * blk) >> 8;
                        int mr = m, mg = (m * 246) >> 8, mb = (m * 232) >> 8;
                        int r, g, b;
                        u8 ny, ncb, ncr, ncb_b, ncr_b;
                        sfx_yuv_to_rgb(v0, cb0, cr0, &r, &g, &b);
                        r += (mr * (255 - r)) >> 8; g += (mg * (255 - g)) >> 8; b += (mb * (255 - b)) >> 8;
                        sfx_rgb_to_yuv(r, g, b, &ny, &ncb, &ncr);
                        yrow0[x] = ny;
                        sfx_yuv_to_rgb(v1, cb0, cr0, &r, &g, &b);
                        r += (mr * (255 - r)) >> 8; g += (mg * (255 - g)) >> 8; b += (mb * (255 - b)) >> 8;
                        sfx_rgb_to_yuv(r, g, b, &ny, &ncb_b, &ncr_b);
                        yrow0[x + 1u] = ny;
                        int scb = (s8)ncb + (s8)ncb_b, scr = (s8)ncr + (s8)ncr_b;
                        if (yrow1) {
                            int v2 = yrow1[x], v3 = yrow1[x + 1u];
                            u8 ncb2, ncr2, ncb3, ncr3;
                            sfx_yuv_to_rgb(v2, cb1, cr1, &r, &g, &b);
                            r += (mr * (255 - r)) >> 8; g += (mg * (255 - g)) >> 8; b += (mb * (255 - b)) >> 8;
                            sfx_rgb_to_yuv(r, g, b, &ny, &ncb2, &ncr2);
                            yrow1[x] = ny;
                            sfx_yuv_to_rgb(v3, cb1, cr1, &r, &g, &b);
                            r += (mr * (255 - r)) >> 8; g += (mg * (255 - g)) >> 8; b += (mb * (255 - b)) >> 8;
                            sfx_rgb_to_yuv(r, g, b, &ny, &ncb3, &ncr3);
                            yrow1[x + 1u] = ny;
                            if (crow1) {
                                crow0[x]      = clamp_s8(scb >> 1);
                                crow0[x + 1u] = clamp_s8(scr >> 1);
                                crow1[x]      = clamp_s8(((s8)ncb2 + (s8)ncb3) >> 1);
                                crow1[x + 1u] = clamp_s8(((s8)ncr2 + (s8)ncr3) >> 1);
                            } else if (crow0) {
                                crow0[x]      = clamp_s8((scb + (s8)ncb2 + (s8)ncb3) >> 2);
                                crow0[x + 1u] = clamp_s8((scr + (s8)ncr2 + (s8)ncr3) >> 2);
                            }
                        } else if (crow0) {
                            crow0[x]      = clamp_s8(scb >> 1);
                            crow0[x + 1u] = clamp_s8(scr >> 1);
                        }
                    } else {
                        /* CineStill Halation: contrast-gated RGB Screen blend (inner orange-red + outer deep crimson) */
                        int v0 = yrow0[x], v1 = yrow0[x + 1u];
                        int ya = (v0 + v1) >> 1;
                        int bg;
                        if (ya <= 145) bg = 256;
                        else if (ya >= 232) bg = 0;
                        else { int t = 232 - ya; bg = (t * t * 35) >> 10; if (bg > 256) bg = 256; }
                        if (bg == 0) continue;
                        int hr = (((a0 * khr_in + a1 * khr_ot) >> 8) * bg) >> 8;
                        int hg = (((a0 * khg_in) >> 8) * bg) >> 8;
                        if (hr > 255) hr = 255;
                        if (hg > 255) hg = 255;
                        if ((hr | hg) == 0) continue;
                        int r, g, b;
                        u8 ny, ncb, ncr, ncb_b, ncr_b;
                        sfx_yuv_to_rgb(v0, cb0, cr0, &r, &g, &b);
                        r += (hr * (255 - r)) >> 8; g += (hg * (255 - g)) >> 8;
                        sfx_rgb_to_yuv(r, g, b, &ny, &ncb, &ncr);
                        yrow0[x] = ny;
                        sfx_yuv_to_rgb(v1, cb0, cr0, &r, &g, &b);
                        r += (hr * (255 - r)) >> 8; g += (hg * (255 - g)) >> 8;
                        sfx_rgb_to_yuv(r, g, b, &ny, &ncb_b, &ncr_b);
                        yrow0[x + 1u] = ny;
                        int scb = (s8)ncb + (s8)ncb_b, scr = (s8)ncr + (s8)ncr_b;
                        if (yrow1) {
                            int v2 = yrow1[x], v3 = yrow1[x + 1u];
                            u8 ncb2, ncr2, ncb3, ncr3;
                            sfx_yuv_to_rgb(v2, cb1, cr1, &r, &g, &b);
                            r += (hr * (255 - r)) >> 8; g += (hg * (255 - g)) >> 8;
                            sfx_rgb_to_yuv(r, g, b, &ny, &ncb2, &ncr2);
                            yrow1[x] = ny;
                            sfx_yuv_to_rgb(v3, cb1, cr1, &r, &g, &b);
                            r += (hr * (255 - r)) >> 8; g += (hg * (255 - g)) >> 8;
                            sfx_rgb_to_yuv(r, g, b, &ny, &ncb3, &ncr3);
                            yrow1[x + 1u] = ny;
                            if (crow1) {
                                crow0[x]      = clamp_s8(scb >> 1);
                                crow0[x + 1u] = clamp_s8(scr >> 1);
                                crow1[x]      = clamp_s8(((s8)ncb2 + (s8)ncb3) >> 1);
                                crow1[x + 1u] = clamp_s8(((s8)ncr2 + (s8)ncr3) >> 1);
                            } else if (crow0) {
                                crow0[x]      = clamp_s8((scb + (s8)ncb2 + (s8)ncb3) >> 2);
                                crow0[x + 1u] = clamp_s8((scr + (s8)ncr2 + (s8)ncr3) >> 2);
                            }
                        } else if (crow0) {
                            crow0[x]      = clamp_s8(scb >> 1);
                            crow0[x + 1u] = clamp_s8(scr >> 1);
                        }
                    }
                }
            }
        }
    }
}

static __attribute__((minsize)) void sfx_rect(u8 *D, u8 *Dc, u32 w, u32 h, u32 st, u32 fmt, u32 y0,
                     int gx1, int gy1, int gx2, int gy2, u8 yv, s8 cbv, s8 crv)
{
    if (gx1 < 0) gx1 = 0;
    if (gx2 > (int)w) gx2 = (int)w;
    if (gy1 < (int)y0) gy1 = (int)y0;
    if (gy2 > (int)(y0 + h)) gy2 = (int)(y0 + h);
    if (gx1 >= gx2 || gy1 >= gy2) return;
    u32 ly1 = (u32)(gy1 - (int)y0), ly2 = (u32)(gy2 - (int)y0);
    for (u32 ly = ly1; ly < ly2; ly++) {
        u8 *row = D + ly * st;
        for (int x = gx1; x < gx2; x++) row[x] = yv;
    }
    u32 hc = fmt == 0 ? h : (h + 1u) >> 1;
    u32 cy1 = fmt == 0 ? ly1 : (ly1 >> 1);
    u32 cy2 = fmt == 0 ? ly2 : ((ly2 + 1u) >> 1);
    if (cy2 > hc) cy2 = hc;
    int cx1 = gx1 & ~1, cx2 = (gx2 + 1) & ~1;
    if (cx2 > (int)w) cx2 = (int)w & ~1;
    u8 cb_b = (u8)cbv, cr_b = (u8)crv;
    for (u32 cy = cy1; cy < cy2; cy++) {
        u8 *crow = Dc + cy * st;
        for (int x = cx1; x < cx2; x += 2) { crow[x] = cb_b; crow[x + 1] = cr_b; }
    }
}

static __attribute__((minsize)) void sfx_blend_rect_slant(u8 *D, u8 *Dc, u32 w, u32 h, u32 st, u32 fmt, u32 y0,
                                 int base_x, int base_y, int dh,
                                 int rx1, int ry1, int rx2, int ry2,
                                 u8 yv, s8 cbv, s8 crv, int alpha)
{
    int gy1 = base_y + ry1, gy2 = base_y + ry2;
    if (gy1 < (int)y0) gy1 = (int)y0;
    if (gy2 > (int)(y0 + h)) gy2 = (int)(y0 + h);
    if (gy1 >= gy2) return;
    u32 hc = fmt == 0 ? h : (h + 1u) >> 1;
    int inv = 256 - alpha;
    for (int gy = gy1; gy < gy2; gy++) {
        int py = gy - base_y;
        int slant = (dh - py) / 7;
        int x1 = base_x + rx1 + slant, x2 = base_x + rx2 + slant;
        if (x1 < 0) x1 = 0;
        if (x2 > (int)w) x2 = (int)w;
        if (x1 >= x2) continue;
        u32 ly = (u32)(gy - (int)y0);
        u8 *row = D + ly * st;
        u32 cy = fmt == 0 ? ly : (ly >> 1);
        int do_c = (cy < hc) && (fmt == 0 || (ly & 1u) == 0);
        u8 *crow = do_c ? (Dc + cy * st) : 0;
        for (int x = x1; x < x2; x++) {
            int ny = (row[x] * inv + yv * alpha + 128) >> 8;
            if (ny > row[x] || alpha >= 200) row[x] = (u8)(ny > 255 ? 255 : ny);
            if (do_c && (x & 1) == 0 && (u32)(x + 1) < w) {
                int ocb = (s8)crow[x], ocr = (s8)crow[x + 1];
                int ncb = (ocb * inv + (int)cbv * alpha) >> 8;
                int ncr = (ocr * inv + (int)crv * alpha) >> 8;
                crow[x]     = clamp_s8(ncb);
                crow[x + 1] = clamp_s8(ncr);
            }
        }
    }
}

/* Compute safe inner margins (top/bot/left/right) for border mode, and paint border on this band */
static __attribute__((noinline, minsize)) void sfx_border(u8 *D, u8 *Dc, u32 W, u32 H, u32 w, u32 h, u32 st, u32 fmt, u32 y0,
                                                 u32 bmode, u32 guide_idx, int *in_r, int *in_b)
{
    static const struct { u16 w, h; } G_ASP[9] = {
        {0,0}, {2390,1000}, {2000,1000}, {1850,1000}, {16,9}, {4,3}, {1,1}, {4,5}, {9,16}
    };
    *in_r = 0; *in_b = 0;
    if (bmode == 0) return;

    if (bmode == 1 || bmode == 2) {
        u32 m = W < H ? W : H;
        int bw = (int)((m * 35u / 1000u) & ~1u);
        if (bw < 8) bw = 8;
        u8 yv = bmode == 1 ? 248 : 12;
        sfx_rect(D, Dc, w, h, st, fmt, y0, 0, 0, (int)W, bw, yv, 0, 0);
        sfx_rect(D, Dc, w, h, st, fmt, y0, 0, (int)H - bw, (int)W, (int)H, yv, 0, 0);
        sfx_rect(D, Dc, w, h, st, fmt, y0, 0, bw, bw, (int)H - bw, yv, 0, 0);
        sfx_rect(D, Dc, w, h, st, fmt, y0, (int)W - bw, bw, (int)W, (int)H - bw, yv, 0, 0);
        if (bmode == 1) {
            int hl = 2;
            sfx_rect(D, Dc, w, h, st, fmt, y0, bw, bw, (int)W - bw, bw + hl, 214, 0, 0);
            sfx_rect(D, Dc, w, h, st, fmt, y0, bw, (int)H - bw - hl, (int)W - bw, (int)H - bw, 214, 0, 0);
            sfx_rect(D, Dc, w, h, st, fmt, y0, bw, bw, bw + hl, (int)H - bw, 214, 0, 0);
            sfx_rect(D, Dc, w, h, st, fmt, y0, (int)W - bw - hl, bw, (int)W - bw, (int)H - bw, 214, 0, 0);
        }
        *in_r = bw; *in_b = bw;
        return;
    }

    if (bmode == 5) {
        int bh = (int)((H * 95u / 1000u) & ~1u);
        if (bh < 24) bh = 24;
        sfx_rect(D, Dc, w, h, st, fmt, y0, 0, 0, (int)W, bh, 14, 0, 0);
        sfx_rect(D, Dc, w, h, st, fmt, y0, 0, (int)H - bh, (int)W, (int)H, 14, 0, 0);
        sfx_rect(D, Dc, w, h, st, fmt, y0, 0, bh - 2, (int)W, bh, 46, 0, 0);
        sfx_rect(D, Dc, w, h, st, fmt, y0, 0, (int)H - bh, (int)W, (int)H - bh + 2, 46, 0, 0);
        int pitch = (int)((W / 12u) & ~1u);
        if (pitch < 20) pitch = 20;
        int hw = (pitch * 48 / 100) & ~1;
        int hh = (bh * 52 / 100) & ~1;
        int r = hh / 6; if (r < 2) r = 2;
        int offx = (pitch - hw) / 2;
        int sy_top = (bh - hh) / 2;
        int sy_bot = (int)H - bh + (bh - hh) / 2;
        for (int strip = 0; strip < 2; strip++) {
            int sy = strip ? sy_bot : sy_top;
            if (sy + hh <= (int)y0 || sy >= (int)(y0 + h)) continue;
            for (int x = offx; x + hw <= (int)W; x += pitch) {
                sfx_rect(D, Dc, w, h, st, fmt, y0, x + r, sy, x + hw - r, sy + r, 244, 0, 0);
                sfx_rect(D, Dc, w, h, st, fmt, y0, x, sy + r, x + hw, sy + hh - r, 244, 0, 0);
                sfx_rect(D, Dc, w, h, st, fmt, y0, x + r, sy + hh - r, x + hw - r, sy + hh, 244, 0, 0);
            }
        }
        *in_b = bh;
        return;
    }

    u32 gw = 0, gh = 0;
    if (bmode == 3) { gw = 2390; gh = 1000; }
    else if (bmode == 4) { gw = 65; gh = 24; }
    else if (bmode == 6 && guide_idx >= 1 && guide_idx <= 8) { gw = G_ASP[guide_idx].w; gh = G_ASP[guide_idx].h; }
    if (!gw || !gh) return;

    u32 target_h = (W * gh) / gw;
    if (target_h + 4u < H) {
        int bar = (int)(((H - target_h) >> 1) & ~1u);
        sfx_rect(D, Dc, w, h, st, fmt, y0, 0, 0, (int)W, bar, 8, 0, 0);
        sfx_rect(D, Dc, w, h, st, fmt, y0, 0, (int)H - bar, (int)W, (int)H, 8, 0, 0);
        *in_b = bar;
    } else {
        u32 target_w = (H * gw) / gh;
        if (target_w + 4u < W) {
            int bar = (int)(((W - target_w) >> 1) & ~1u);
            sfx_rect(D, Dc, w, h, st, fmt, y0, 0, 0, bar, (int)H, 8, 0, 0);
            sfx_rect(D, Dc, w, h, st, fmt, y0, (int)W - bar, 0, (int)W, (int)H, 8, 0, 0);
            *in_r = bar;
        }
    }
}

static __attribute__((minsize)) void sfx_draw_seg_char(u8 *D, u8 *Dc, u32 w, u32 h, u32 st, u32 fmt, u32 y0,
                              int bx, int by, int u, char ch,
                              u8 cy, s8 ccb, s8 ccr, u8 gy, s8 gcb, s8 gcr)
{
    static const u8 DIG[10] = { 0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f };
    int dw = 5 * u, dh = 9 * u, gpad = u > 3 ? (u / 2) : 1;
    int segs[7][4] = {
        { u,        0,         dw - u, u         },
        { dw - u,   u,         dw,     4 * u     },
        { dw - u,   5 * u,     dw,     dh - u    },
        { u,        dh - u,    dw - u, dh        },
        { 0,        5 * u,     u,      dh - u    },
        { 0,        u,         u,      4 * u     },
        { u,        4 * u,     dw - u, 5 * u     },
    };
    if (ch >= '0' && ch <= '9') {
        u8 m = DIG[ch - '0'];
        for (int s = 0; s < 7; s++) if (m & (1u << s))
            sfx_blend_rect_slant(D, Dc, w, h, st, fmt, y0, bx, by, dh,
                                 segs[s][0] - gpad, segs[s][1] - gpad, segs[s][2] + gpad, segs[s][3] + gpad,
                                 gy, gcb, gcr, 110);
        for (int s = 0; s < 7; s++) if (m & (1u << s))
            sfx_blend_rect_slant(D, Dc, w, h, st, fmt, y0, bx, by, dh,
                                 segs[s][0], segs[s][1], segs[s][2], segs[s][3],
                                 cy, ccb, ccr, 236);
    } else if (ch == '\'') {
        sfx_blend_rect_slant(D, Dc, w, h, st, fmt, y0, bx, by, dh, -gpad, -gpad, u + gpad, 2 * u + gpad, gy, gcb, gcr, 110);
        sfx_blend_rect_slant(D, Dc, w, h, st, fmt, y0, bx, by, dh, 0, 0, u, 2 * u, cy, ccb, ccr, 236);
    } else if (ch == '.') {
        sfx_blend_rect_slant(D, Dc, w, h, st, fmt, y0, bx, by, dh, -gpad, dh - u - gpad, u + gpad, dh + gpad, gy, gcb, gcr, 110);
        sfx_blend_rect_slant(D, Dc, w, h, st, fmt, y0, bx, by, dh, 0, dh - u, u, dh, cy, ccb, ccr, 236);
    }
}

static __attribute__((noinline, minsize)) void sfx_date_stamp(u8 *D, u8 *Dc, u32 W, u32 H, u32 w, u32 h, u32 st, u32 fmt, u32 y0,
                                                     u32 dmode, u32 dstyle, int in_r, int in_b)
{
    if (dmode == 0 || dmode > 3) return;
    u32 ymd = nova_rtc_ymd;
    u32 yr = ymd / 10000u, mo = (ymd / 100u) % 100u, dy = ymd % 100u;
    if (yr < 2000u || yr > 2099u || mo < 1u || mo > 12u || dy < 1u || dy > 31u) { yr = 2026; mo = 12; dy = 15; }
    char s[12]; int n = 0;
    if (dmode == 1) {
        s[n++] = '\''; s[n++] = (char)('0' + (yr / 10u) % 10u); s[n++] = (char)('0' + yr % 10u);
        s[n++] = ' ';  s[n++] = (char)('0' + mo / 10u);         s[n++] = (char)('0' + mo % 10u);
        s[n++] = ' ';  s[n++] = (char)('0' + dy / 10u);         s[n++] = (char)('0' + dy % 10u);
    } else if (dmode == 2) {
        s[n++] = (char)('0' + (yr / 1000u) % 10u); s[n++] = (char)('0' + (yr / 100u) % 10u);
        s[n++] = (char)('0' + (yr / 10u) % 10u);   s[n++] = (char)('0' + yr % 10u);
        s[n++] = '.'; s[n++] = (char)('0' + mo / 10u); s[n++] = (char)('0' + mo % 10u);
        s[n++] = '.'; s[n++] = (char)('0' + dy / 10u); s[n++] = (char)('0' + dy % 10u);
    } else {
        s[n++] = (char)('0' + mo / 10u);         s[n++] = (char)('0' + mo % 10u);
        s[n++] = ' ';  s[n++] = (char)('0' + dy / 10u);         s[n++] = (char)('0' + dy % 10u);
        s[n++] = ' ';  s[n++] = '\''; s[n++] = (char)('0' + (yr / 10u) % 10u); s[n++] = (char)('0' + yr % 10u);
    }

    int u = (int)(W / 260u);
    if (u < 2) u = 2;
    if (u > 24) u = 24;
    int dh = 9 * u, total_w = 0;
    for (int i = 0; i < n; i++) total_w += (s[i] >= '0' && s[i] <= '9') ? (7 * u) : (3 * u);
    total_w -= 2 * u;

    int mx = (int)(W * 45u / 1000u), my = (int)(H * 45u / 1000u);
    int bx = (int)W - in_r - mx - total_w;
    int by = (int)H - in_b - my - dh;
    if (bx < 8) bx = 8;
    if (by < 8) by = 8;

    if (by + dh + u < (int)y0 || by - u >= (int)(y0 + h)) return;

    /* Signed s8 chroma palettes: { core Y, core Cb, core Cr, glow Y, glow Cb, glow Cr } */
    static const struct { u8 cy; s8 ccb, ccr; u8 gy; s8 gcb, gcr; } PAL[3] = {
        { 212, -74,  88,  156, -50,  66 },   /* 0: Amber glow (Contax/GR quartz orange-amber) */
        { 244,  -8,   6,  192,  -4,   4 },   /* 1: Warm white */
        { 158, -46, 108,  114, -30,  82 },   /* 2: Red glow */
    };
    u32 idx = dstyle < 3u ? dstyle : 0u;
    int cx = bx;
    for (int i = 0; i < n; i++) {
        if (s[i] != ' ')
            sfx_draw_seg_char(D, Dc, w, h, st, fmt, y0, cx, by, u, s[i],
                              PAL[idx].cy, PAL[idx].ccb, PAL[idx].ccr,
                              PAL[idx].gy, PAL[idx].gcb, PAL[idx].gcr);
        cx += (s[i] >= '0' && s[i] <= '9') ? (7 * u) : (3 * u);
    }
}

static void stillfx_apply_band(const u8 *fullY, const u8 *fullC, const u8 *bandC,
                               u32 full_st, u32 full_H, int full_ok,
                               u8 *D, u8 *Dc, u32 W, u32 H, u32 w, u32 h, u32 st, u32 fmt, u32 y0, u32 cfg_word)
{
    u32 bmode  = (cfg_word >> 4) & 0xfu;
    u32 dmode  = (cfg_word >> 8) & 0x3u;
    u32 dstyle = (cfg_word >> 10) & 0x3u;
    u32 gidx   = (cfg_word >> 12) & 0xfu;
    u32 gmode  = (cfg_word >> 16) & 0x3u;
    u32 gstr   = (cfg_word >> 18) & 0x3u;
    if (!bmode && !dmode && !gmode) return;

    /* 1. Highlight glow / halation first (so it never bleeds over borders or date stamp) */
    if (gmode) {
        u32 refY0 = full_ok ? y0 : 0u;
        sfx_glow_stream(fullY, fullC, bandC, full_st, full_H, refY0, D, Dc, w, h, st, fmt, gmode, gstr);
    }

    /* 2. Film border & 3. Quartz date stamp */
    int in_r = 0, in_b = 0;
    if (bmode) sfx_border(D, Dc, W, H, w, h, st, fmt, y0, bmode, gidx, &in_r, &in_b);
    if (dmode) sfx_date_stamp(D, Dc, W, H, w, h, st, fmt, y0, dmode, dstyle, in_r, in_b);
}
