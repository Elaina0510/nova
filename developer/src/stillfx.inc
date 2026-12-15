/* stillfx.inc - Static-photo YUV band post-processing (1/8-scale Streaming Glow/Halation + Film Borders + Quartz Date Stamp).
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

#define SFX_MAXGW 600u                   /* G9G_MAXW (4800) / 8 */
#define SFX_RING  7u                     /* max 2*rad + 1 for rad <= 3 */
_Static_assert(sizeof(g_ring) >= (SFX_RING * 2u + 2u) * SFX_MAXGW, "g_ring too small for streaming glow");

static inline u8 clamp_s8(int v)
{
    if (v < -127) v = -127;
    if (v > 127) v = 127;
    return (u8)(s8)v;
}

typedef struct {
    const u8 *srcY;
    u32 W, srcH, srcSt, gw, srcGh;
    int thr, span2, rad, win;
    int r1_next, r2_next;
    u8 *r1;      /* SFX_RING * SFX_MAXGW */
    u8 *r2;      /* SFX_RING * SFX_MAXGW */
} sfx_gctx;

/* Extract one 1/8-scale highlight row (4 anti-aliased samples per 8x8 block) + 2-pass horizontal box blur */
static __attribute__((noinline, minsize)) void sfx_g_row(const sfx_gctx *c, int gy, u8 *dst)
{
    if (gy < 0) gy = 0;
    if (gy >= (int)c->srcGh) gy = (int)c->srcGh - 1;
    u32 y0 = (u32)gy * 8u + 1u; if (y0 >= c->srcH) y0 = c->srcH - 1u;
    u32 y1 = (u32)gy * 8u + 5u; if (y1 >= c->srcH) y1 = c->srcH - 1u;
    const u8 *row0 = c->srcY + y0 * c->srcSt;
    const u8 *row1 = c->srcY + y1 * c->srcSt;
    u32 gw = c->gw, W = c->W;
    int thr = c->thr, span2 = c->span2;

    for (u32 gx = 0; gx < gw; gx++) {
        u32 x0 = gx * 8u + 1u; if (x0 >= W) x0 = W - 1u;
        u32 x1 = gx * 8u + 5u; if (x1 >= W) x1 = W - 1u;
        int p0 = row0[x0], p1 = row0[x1], p2 = row1[x0], p3 = row1[x1];
        int mx = p0;
        if (p1 > mx) mx = p1;
        if (p2 > mx) mx = p2;
        if (p3 > mx) mx = p3;
        int val = (((p0 + p1 + p2 + p3) >> 2) + mx) >> 1;
        if (val <= thr) dst[gx] = 0;
        else {
            int d = val - thr;
            int e = (d * d * 255) / span2;
            dst[gx] = (u8)(e > 255 ? 255 : e);
        }
    }

    int rad = c->rad, win = c->win;
    u8 tmp[SFX_MAXGW];
    for (int pass = 0; pass < 2; pass++) {
        int sum = dst[0] * (rad + 1);
        for (int k = 1; k <= rad; k++) sum += dst[k < (int)gw ? k : (int)gw - 1];
        for (int x = 0; x < (int)gw; x++) {
            tmp[x] = (u8)((sum + rad) / win);
            int xo = x - rad; if (xo < 0) xo = 0;
            int xi = x + rad + 1; if (xi >= (int)gw) xi = (int)gw - 1;
            sum += dst[xi] - dst[xo];
        }
        for (u32 x = 0; x < gw; x++) dst[x] = tmp[x];
    }
}

static void sfx_g_vavg(const u8 *ring, int center, int rad, int win, u32 gw, u8 *dst)
{
    const u8 *ptrs[SFX_RING];
    int cnt = 0;
    for (int k = -rad; k <= rad; k++) {
        int idx = (center + k) % (int)SFX_RING;
        if (idx < 0) idx += (int)SFX_RING;
        ptrs[cnt++] = ring + (u32)idx * SFX_MAXGW;
    }
    for (u32 x = 0; x < gw; x++) {
        int s = rad;
        for (int i = 0; i < cnt; i++) s += ptrs[i][x];
        dst[x] = (u8)(s / win);
    }
}

static void sfx_g_ensure_r1(sfx_gctx *c, int m_max)
{
    while (c->r1_next <= m_max) {
        int slot = c->r1_next % (int)SFX_RING;
        if (slot < 0) slot += (int)SFX_RING;
        sfx_g_row(c, c->r1_next, c->r1 + (u32)slot * SFX_MAXGW);
        c->r1_next++;
    }
}

static void sfx_g_ensure_r2(sfx_gctx *c, int j_max)
{
    while (c->r2_next <= j_max) {
        sfx_g_ensure_r1(c, c->r2_next + c->rad);
        int slot = c->r2_next % (int)SFX_RING;
        if (slot < 0) slot += (int)SFX_RING;
        sfx_g_vavg(c->r1, c->r2_next, c->rad, c->win, c->gw, c->r2 + (u32)slot * SFX_MAXGW);
        c->r2_next++;
    }
}

static void sfx_g_out(sfx_gctx *c, int k, u8 *dst)
{
    sfx_g_ensure_r2(c, k + c->rad);
    sfx_g_vavg(c->r2, k, c->rad, c->win, c->gw, dst);
}

/* 1/8-scale seamless streaming optical Bloom & CineStill Halation (8px cells, zero extra BSS) */
static __attribute__((noinline)) void sfx_glow_stream(const u8 *srcY, u32 srcSt, u32 srcH, u32 refY0,
                                                      u8 *D, u8 *Dc, u32 w, u32 h, u32 st, u32 fmt, u32 gmode, u32 gstr)
{
    static const u8 KY_MIST[3] = {  55,  95, 145 };
    static const u8 KY_HALO[3] = {  52,  88, 130 };
    static const u8 KY_BOTH[3] = {  64, 110, 160 };
    static const u8 KR_HALO[3] = {  48,  82, 120 };
    static const u8 KB_HALO[3] = {  28,  48,  72 };
    static const u8 KR_BOTH[3] = {  38,  66,  98 };
    static const u8 KB_BOTH[3] = {  22,  38,  56 };

    u32 si = gstr > 2u ? 2u : gstr;
    u32 gw = (w + 7u) >> 3;
    if (gw < 2u) return;
    if (gw > SFX_MAXGW) gw = SFX_MAXGW;

    sfx_gctx c;
    c.srcY  = srcY;
    c.W     = w;
    c.srcH  = srcH;
    c.srcSt = srcSt;
    c.gw    = gw;
    c.srcGh = (srcH + 7u) >> 3;
    if (c.srcGh < 1u) c.srcGh = 1u;
    /* High threshold protects midtones/skin/walls; only true highlights & light sources bloom */
    c.thr   = gmode == 2 ? 216 : gmode == 3 ? 202 : 194;
    int sp  = 255 - c.thr;
    c.span2 = sp * sp;
    c.rad   = 1 + (int)si;               /* 1, 2, or 3 cells on 1/8 grid -> tight 16..50px photographic halo */
    c.win   = c.rad * 2 + 1;

    u8 *base = &g_ring[0][0];
    c.r1 = base;
    c.r2 = base + SFX_RING * SFX_MAXGW;
    u8 *out0 = base + SFX_RING * 2u * SFX_MAXGW;
    u8 *out1 = out0 + SFX_MAXGW;

    int oy0 = (int)(refY0 >> 3);
    c.r1_next = oy0 - c.rad * 2;
    c.r2_next = oy0 - c.rad;

    int cur_oy = oy0;
    sfx_g_out(&c, cur_oy, out0);
    sfx_g_out(&c, cur_oy + 1, out1);

    int ky  = gmode == 1 ? KY_MIST[si] : gmode == 2 ? KY_HALO[si] : KY_BOTH[si];
    int kcr = gmode == 2 ? KR_HALO[si] : gmode == 3 ? KR_BOTH[si] : 0;
    int kcb = gmode == 2 ? KB_HALO[si] : gmode == 3 ? KB_BOTH[si] : 0;
    int desat = (gmode == 1);
    u32 hc = fmt == 0 ? h : (h + 1u) >> 1;

    for (u32 ly = 0; ly < h; ly += 2u) {
        u32 gy = refY0 + ly;
        int oy = (int)(gy >> 3);
        while (cur_oy < oy) {
            u8 *sw = out0; out0 = out1; out1 = sw;
            cur_oy++;
            sfx_g_out(&c, cur_oy + 1, out1);
        }
        u32 fy = (gy & 7u) << 5;         /* 0..224 */
        u32 ify = 256u - fy;
        u8 *yrow0 = D + ly * st;
        u8 *yrow1 = (ly + 1u < h) ? (yrow0 + st) : 0;
        u32 cy0 = fmt == 0 ? ly : (ly >> 1);
        u8 *crow0 = (cy0 < hc) ? (Dc + cy0 * st) : 0;
        u8 *crow1 = (fmt == 0 && ly + 1u < hc) ? (Dc + (ly + 1u) * st) : 0;

        for (u32 x = 0; x + 1u < w; x += 2u) {
            u32 gx = x >> 3;
            u32 gx1 = gx + 1u < gw ? gx + 1u : gw - 1u;
            u32 fx = (x & 7u) << 5;      /* 0, 64, 128, 192 */
            u32 ifx = 256u - fx;
            u32 top = out0[gx] * ifx + out0[gx1] * fx;
            u32 bot = out1[gx] * ifx + out1[gx1] * fx;
            int g = (int)((top * ify + bot * fy + 32768u) >> 16);
            if (g < 2) continue;

            int v0 = yrow0[x], v1 = yrow0[x + 1u];
            int y_avg = (v0 + v1) >> 1;
            int add = (g * ky) >> 8;
            if (add > 0) {
                yrow0[x]      = (u8)(v0 + ((add * (255 - v0)) >> 8));
                yrow0[x + 1u] = (u8)(v1 + ((add * (255 - v1)) >> 8));
                if (yrow1) {
                    int v2 = yrow1[x], v3 = yrow1[x + 1u];
                    yrow1[x]      = (u8)(v2 + ((add * (255 - v2)) >> 8));
                    yrow1[x + 1u] = (u8)(v3 + ((add * (255 - v3)) >> 8));
                }
            }
            if (crow0) {
                if (desat) {
                    int ds = (add * 64) >> 8;
                    int cb = (s8)crow0[x], cr = (s8)crow0[x + 1u];
                    crow0[x]      = clamp_s8(cb - ((cb * ds) >> 8));
                    crow0[x + 1u] = clamp_s8(cr - ((cr * ds) >> 8));
                    if (crow1) {
                        int cb2 = (s8)crow1[x], cr2 = (s8)crow1[x + 1u];
                        crow1[x]      = clamp_s8(cb2 - ((cb2 * ds) >> 8));
                        crow1[x + 1u] = clamp_s8(cr2 - ((cr2 * ds) >> 8));
                    }
                } else {
                    /* Physically-proportioned CineStill red-orange halo; bright lamp core stays white-hot */
                    int core_w = (246 - y_avg) * 2;
                    if (core_w < 0) core_w = 0;
                    if (core_w > 255) core_w = 255;
                    int dcr = (((g * kcr) >> 8) * core_w) >> 8;
                    int dcb = (((g * kcb) >> 8) * core_w) >> 8;
                    crow0[x]      = clamp_s8((s8)crow0[x] - dcb);
                    crow0[x + 1u] = clamp_s8((s8)crow0[x + 1u] + dcr);
                    if (crow1) {
                        crow1[x]      = clamp_s8((s8)crow1[x] - dcb);
                        crow1[x + 1u] = clamp_s8((s8)crow1[x + 1u] + dcr);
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

static void stillfx_apply_band(const u8 *fullY, u32 full_st, u32 full_H, u32 shot_key,
                               u8 *D, u8 *Dc, u32 W, u32 H, u32 w, u32 h, u32 st, u32 fmt, u32 y0, u32 cfg_word)
{
    (void)shot_key;
    u32 bmode  = (cfg_word >> 4) & 0xfu;
    u32 dmode  = (cfg_word >> 8) & 0x3u;
    u32 dstyle = (cfg_word >> 10) & 0x3u;
    u32 gidx   = (cfg_word >> 12) & 0xfu;
    u32 gmode  = (cfg_word >> 16) & 0x3u;
    u32 gstr   = (cfg_word >> 18) & 0x3u;
    if (!bmode && !dmode && !gmode) return;

    /* 1. Highlight glow / halation first (so it never bleeds over borders or date stamp) */
    if (gmode) {
        u32 refY0 = (full_H == H && H > h) ? y0 : 0u;
        sfx_glow_stream(fullY, full_st, full_H, refY0, D, Dc, w, h, st, fmt, gmode, gstr);
    }

    /* 2. Film border & 3. Quartz date stamp */
    int in_r = 0, in_b = 0;
    if (bmode) sfx_border(D, Dc, W, H, w, h, st, fmt, y0, bmode, gidx, &in_r, &in_b);
    if (dmode) sfx_date_stamp(D, Dc, W, H, w, h, st, fmt, y0, dmode, dstyle, in_r, in_b);
}
