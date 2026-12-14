/* Small software renderer for the NOVA menu: alpha blending, anti-aliased rounded rectangles, discs, convex polygons,
 * 4-bit RLE fonts with kerning and tracking (the M-Film film OS format), icons. */
#include "gfx.h"
#include "i18n.h"
u32 *g_fb;
/* The renderer works on a horizontal band of the screen (rows by0 .. by0+bh): the camera has no safe place for a full
 * 1.4 MiB back buffer, so a frame is produced by drawing the same scene once per band. g_fb points at the band's row 0. */
static int by0, bh = SCR_H, bx0, bw = SCR_W, gstr = SCR_W;   /* target: rows by0..by0+bh, columns bx0..bx0+bw, row stride */
static int ux0, uy0, ux1 = SCR_W, uy1 = SCR_H;         /* user clip */
static int cx0, cy0, cx1 = SCR_W, cy1 = SCR_H;         /* effective clip = user clip within the band */
static void eff(void) { cx0 = ux0 > bx0 ? ux0 : bx0; cx1 = ux1 < bx0 + bw ? ux1 : bx0 + bw; if (cx1 < cx0) cx1 = cx0; cy0 = uy0 > by0 ? uy0 : by0; cy1 = uy1 < by0 + bh ? uy1 : by0 + bh; if (cy1 < cy0) cy1 = cy0; }
#define ROW(y) (g_fb + ((y) - by0) * gstr - bx0)
void g_band(u32 *buf, int y0, int h) { g_fb = buf; by0 = y0; bh = h; bx0 = 0; bw = SCR_W; gstr = SCR_W; eff(); }
/* any rectangle as target (a HUD sprite): buf holds rows y0..y0+h-1, columns x0..x0+w-1, stride words per row */
void g_target(u32 *buf, int x0, int y0, int w, int h, int stride) { g_fb = buf; by0 = y0; bh = h; bx0 = x0; bw = w; gstr = stride; eff(); }
/* 0xAARRGGBB -> the camera's OSD word 0xRRGGBBAA, in place; alpha 0 becomes 0 (= transparent, ours to reclaim) */
void g_to_osd(u32 *px, int w, int h, int stride)
{
    for (int y = 0; y < h; y++) { u32 *p = px + y * stride; for (int x = 0; x < w; x++) { u32 c = p[x], a = c >> 24; p[x] = a ? (c << 8) | a : 0; } }
}
void g_init(u32 *bb) { g_band(bb, 0, SCR_H); g_noclip(); }
void g_clip(int x, int y, int w, int h) { ux0 = x < 0 ? 0 : x; uy0 = y < 0 ? 0 : y; ux1 = x + w > SCR_W ? SCR_W : x + w; uy1 = y + h > SCR_H ? SCR_H : y + h; if (ux1 < ux0) ux1 = ux0; if (uy1 < uy0) uy1 = uy0; eff(); }
void g_noclip(void) { ux0 = 0; uy0 = 0; ux1 = SCR_W; uy1 = SCR_H; eff(); }
int  g_rows(int *y0, int *y1) { *y0 = cy0; *y1 = cy1; return cy1 > cy0 && cx1 > cx0; }
void g_getclip(int *x0, int *y0, int *x1, int *y1) { *x0 = cx0; *y0 = cy0; *x1 = cx1; *y1 = cy1; }
u32 *g_row(int y) { return ROW(y); }
static inline u32 mul8(u32 v, u32 a) { return (v * a * 257u + 32768u) >> 16; }
static inline void blend(u32 *d, u32 c, u32 a)      /* a = 0..255 coverage, combined with the alpha of c */
{
    a = mul8(a, c >> 24);
    if (a == 0) return;
    if (a >= 255) { *d = c | 0xff000000u; return; }
    u32 o = *d, ia = 255 - a;
    static u32 lc, la, lo, lres; static int lvalid;                 /* flat areas repeat the same (colour, coverage, destination) */
    if (lvalid && lc == c && la == a && lo == o) { *d = lres; return; }
    u32 r = mul8((c >> 16) & 255, a) + mul8((o >> 16) & 255, ia);
    u32 g = mul8((c >> 8) & 255, a) + mul8((o >> 8) & 255, ia);
    u32 b = mul8(c & 255, a) + mul8(o & 255, ia);
    u32 oa = a + mul8(o >> 24, ia);
    *d = lres = (oa << 24) | (r << 16) | (g << 8) | b; lc = c; la = a; lo = o; lvalid = 1;
}
u32 g_mix(u32 o, u32 c, u32 a) { u32 t = o; blend(&t, c, a); return t; }
void g_plot(int x, int y, u32 c) { if (x >= cx0 && x < cx1 && y >= cy0 && y < cy1) blend(ROW(y) + x, c, 255); }
void g_clear(u32 c) { for (int y = by0; y < by0 + bh; y++) { u32 *p = ROW(y); for (int x = bx0; x < bx0 + bw; x++) p[x] = c; } }
void g_fill(int x, int y, int w, int h, u32 c)
{
    int x1 = x + w, y1 = y + h;
    if (x < cx0) x = cx0; if (y < cy0) y = cy0; if (x1 > cx1) x1 = cx1; if (y1 > cy1) y1 = cy1;
    if ((c >> 24) == 255) { for (int j = y; j < y1; j++) { u32 *p = ROW(j); for (int i = x; i < x1; i++) p[i] = c; } }
    else if (c >> 24) for (int j = y; j < y1; j++) { u32 *p = ROW(j); for (int i = x; i < x1; i++) blend(p + i, c, 255); }
}
void g_dim(int x, int y, int w, int h, int k)
{
    int x1 = x + w, y1 = y + h; if (k >= 256) return; if (k < 0) k = 0;
    if (x < cx0) x = cx0; if (y < cy0) y = cy0; if (x1 > cx1) x1 = cx1; if (y1 > cy1) y1 = cy1;
    for (int j = y; j < y1; j++) { u32 *p = ROW(j);
        for (int i = x; i < x1; i++) { u32 o = p[i]; p[i] = (o & 0xff000000u) | ((((o & 0xff00ffu) * (u32)k) >> 8) & 0xff00ffu) | ((((o & 0xff00u) * (u32)k) >> 8) & 0xff00u); } }
}
void g_vgrad(int x, int y, int w, int h, u32 t, u32 b)
{
    for (int j = 0; j < h; j++) {
        int yy = y + j; if (yy < cy0 || yy >= cy1) continue;
        u32 k = h > 1 ? (u32)j * 255 / (u32)(h - 1) : 0, ik = 255 - k;
        u32 c = ((mul8(t >> 24, ik) + mul8(b >> 24, k)) << 24) | ((mul8((t >> 16) & 255, ik) + mul8((b >> 16) & 255, k)) << 16)
              | ((mul8((t >> 8) & 255, ik) + mul8((b >> 8) & 255, k)) << 8) | (mul8(t & 255, ik) + mul8(b & 255, k));
        g_fill(x, yy, w, 1, c);
    }
}
/* coverage (0..255) of pixel (px,py) inside a quarter disc of radius r centred at (0,0), px,py >= 0, 4x4 supersampling */
static u32 corner_cov(int px, int py, int r)
{
    int n = 0, rr = r * 8; rr *= rr;
    for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++) { int X = px * 8 + sx * 2 + 1, Y = py * 8 + sy * 2 + 1; if (X * X + Y * Y <= rr) n++; }
    return (u32)n * 255 / 16;
}
static void rrect_cov(int x, int y, int w, int h, int r, u32 c, int inner_r, int t)
{
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2; if (r * 2 > h) r = h / 2;
    int ja = cy0 - y, jb = cy1 - y; if (ja < 0) ja = 0; if (jb > h) jb = h;
    for (int j = ja; j < jb; j++) {
        int yy = y + j;
        u32 *p = ROW(yy);
        int dy = j < r ? r - 1 - j : (j >= h - r ? j - (h - r) : -1);
        if (!t) {                                                      /* filled shape: only the corner pixels need coverage, the rest is a plain span */
            int e = dy >= 0 ? r : 0, a0 = x + e, a1 = x + w - e;
            if (a0 < cx0) a0 = cx0; if (a1 > cx1) a1 = cx1;
            if ((c >> 24) == 255) { for (int xx = a0; xx < a1; xx++) p[xx] = c; } else for (int xx = a0; xx < a1; xx++) blend(p + xx, c, 255);
            for (int i = 0; i < e; i++) { u32 a = corner_cov(r - 1 - i, dy, r); if (!a) continue;
                int xl = x + i, xr = x + w - 1 - i; if (xl >= cx0 && xl < cx1) blend(p + xl, c, a); if (xr >= cx0 && xr < cx1 && xr != xl) blend(p + xr, c, a); }
            continue;
        }
        for (int i = 0; i < w; i++) {
            int xx = x + i; if (xx < cx0 || xx >= cx1) continue;
            int dx = i < r ? r - 1 - i : (i >= w - r ? i - (w - r) : -1);
            u32 a = 255;
            if (dx >= 0 && dy >= 0) a = corner_cov(dx, dy, r);
            int ii = i - t, jj = j - t, iw = w - 2 * t, ih = h - 2 * t; u32 ia = 0;
            if (ii >= 0 && jj >= 0 && ii < iw && jj < ih) {
                int ir = inner_r, ddx = ii < ir ? ir - 1 - ii : (ii >= iw - ir ? ii - (iw - ir) : -1), ddy = jj < ir ? ir - 1 - jj : (jj >= ih - ir ? jj - (ih - ir) : -1);
                ia = (ddx >= 0 && ddy >= 0) ? corner_cov(ddx, ddy, ir) : 255;
            }
            a = a > ia ? a - ia : 0;
            if (a) blend(p + xx, c, a);
        }
    }
}
void g_rrect(int x, int y, int w, int h, int r, u32 c) { rrect_cov(x, y, w, h, r, c, 0, 0); }
void g_rframe(int x, int y, int w, int h, int r, int t, u32 c) { rrect_cov(x, y, w, h, r, c, r > t ? r - t : 0, t); }
/* ---- text: 4-bit RLE glyphs, advances and kerning in 1/16 px ----
 * phase 4: every public text function translates its string once (tr(), i18n.c) and then draws it raw; accented Latin
 * letters the font does not hold are drawn as base letter + mark (font.cc, gen/mkassets.py); letters of other scripts come
 * from the language's glyph pack (i18n_glyph). */
static int find(const font *f, unsigned cp)
{
    if (cp - 32u < (unsigned)f->n && f->cp[cp - 32u] == cp) return (int)(cp - 32u);
    for (int i = 0; i < f->n; i++) if (f->cp[i] == cp) return i;
    return -1;
}
static int qmark(const font *f) { for (int i = 0; i < f->n; i++) if (f->cp[i] == '?') return i; return 0; }
static int fallback_gi(const font *f, unsigned cp)
{
    unsigned alt = 0;
    switch (cp) {
    case 0x00d7: alt = 'x'; break;
    case 0x00b1: alt = '+'; break;
    case 0x2039: alt = '<'; break;
    case 0x203a: alt = '>'; break;
    case 0x00b7: alt = '.'; break;
    case 0x201c: case 0x201d: alt = '"'; break;
    case 0x2026: alt = '.'; break;
    default: break;
    }
    if (alt) { int gi = find(f, alt); if (gi >= 0) return gi; }
    return qmark(f);
}
static const comp *comp_of(const font *f, unsigned cp)
{
    int lo = 0, hi = f->ncomp;
    while (lo < hi) { int m = (lo + hi) >> 1; if (f->cc[m].cp == cp) return &f->cc[m]; if (f->cc[m].cp < cp) lo = m + 1; else hi = m; }
    return 0;
}
static unsigned next_cp(const char **s)
{
    const u8 *p = (const u8 *)*s; unsigned c = *p++;
    if (c >= 0xf0 && p[0] && p[1] && p[2]) { c = ((c & 7) << 18) | ((p[0] & 63) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; }
    else if (c >= 0xe0 && p[0] && p[1]) { c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
    else if (c >= 0xc0 && p[0]) { c = ((c & 31) << 6) | (p[0] & 63); p += 1; }
    *s = (const char *)p; return c;
}
static int kern_of(const font *f, int a, int b)
{
    if (!f->kp || a < 0 || b < 0) return 0;
    for (int i = f->ks[a]; i < f->ks[a + 1]; i++) if (f->kp[i].b == b) return f->kp[i].k;
    return 0;
}
/* cn/ can pack Chinese glyphs as one bit a pixel instead of the 4-bit RLE the asset fonts use, which is what lets the
 * glyph cache hold twice as many. cn_bits_blob() is weak: absent from a build without the add-on, and it answers
 * whether a blob handed to glyph_draw is such a payload. Nothing else in the renderer changes. */
extern int cn_bits_blob(const u8 *p) __attribute__((weak));
#ifdef CN_HOST
u32 gfx_bits_calls, gfx_bits_ink;               /* host diagnostics: one-bit glyphs drawn and ink pixels */
#endif

static void bits_draw(const glyph *g, const u8 *p, int x, int ytop, u32 c)
{
    int gx = x + g->bx, gy = ytop + g->by, w = g->w, h = g->h, bpr = (w + 7) >> 3;
    int full = gx >= cx0 && gx + w <= cx1;
    for (int row = 0; row < h; row++) {
        int yy = gy + row;
        if (yy < cy0 || yy >= cy1) continue;
        const u8 *rp = p + (u32)row * bpr;
        u32 *d = ROW(yy);
        for (int col = 0; col < w; col++)
            if ((rp[col >> 3] >> (7 - (col & 7))) & 1) {
                int xx = gx + col;
                if (full || (xx >= cx0 && xx < cx1)) {
                    blend(d + xx, c, 255);
#ifdef CN_HOST
                    gfx_bits_ink++;
#endif
                }
            }
    }
}
static void glyph_draw(const glyph *g, const u8 *blob, int x, int ytop, u32 c)
{
    if (!g->w || ytop + g->by >= cy1 || ytop + g->by + g->h <= cy0 || x + g->bx >= cx1 || x + g->bx + g->w <= cx0) return;
    if (cn_bits_blob && cn_bits_blob(blob + g->off)) { bits_draw(g, blob + g->off, x, ytop, c); return; }
    const u8 *p = blob + g->off; int gx = x + g->bx, gy = ytop + g->by, col = 0, row = 0, w = g->w, h = g->h;
    int full = gx >= cx0 && gx + w <= cx1;
    while (row < h) {
        int b = *p++, run, val;
        if (b & 0x80) { run = (b & 0x7f) + 1; val = 0; } else { run = (b >> 4) + 1; val = b & 15; }
        if (!val) { col += run; while (col >= w) { col -= w; row++; } continue; }
        int yy = gy + row;
        while (run--) {
            if (yy >= cy0 && yy < cy1) { int xx = gx + col; if (full || (xx >= cx0 && xx < cx1)) blend(ROW(yy) + xx, c, (u32)val * 17); }
            if (++col == w) { col = 0; row++; yy = gy + row; }
        }
    }
}
static int text16(const font *f, int x, int ytop, const char *s, u32 c, int track, int draw)
{
    int pen = x * 16, prev = -1, any = 0;
    if (draw && (ytop >= cy1 + 6 || ytop + f->height + 4 <= cy0)) draw = 0;      /* line outside this band: only measure (marks may rise ~6 px) */
    while (*s) {
        unsigned cp = next_cp(&s); const u8 *blob = asset_blob; const glyph *g, *mk = 0; glyph mg; int gi = find(f, cp);
        if (!draw) { int a = i18n_adv16(f, cp);                       /* b34: measuring must not read the card -- a
                                                                       * line is measured in every band it is not drawn
                                                                       * in, and each miss was two SD commands */
            if (a) { pen += a + track; prev = -1; any = 1; continue; } }
        if (gi < 0) {
            const comp *cm = f->ncomp ? comp_of(f, cp) : 0;
            if (cm) { gi = cm->base; mg = f->cmark[cm->mark]; mg.bx = cm->bx; mg.by = cm->by; mk = &mg; }
            else { const glyph *eg = i18n_glyph(f, cp, &blob); if (!eg) { gi = fallback_gi(f, cp); blob = asset_blob; } else { g = eg; goto have; } }
        }
        g = &f->g[gi];
    have:
        if (any) pen += kern_of(f, prev, gi);
        if (draw) { glyph_draw(g, blob, (pen + 8) >> 4, ytop, c); if (mk) glyph_draw(mk, asset_blob, (pen + 8) >> 4, ytop, c); }
        pen += g->adv16 + track; prev = gi; any = 1;
    }
    if (any) pen -= track;
    return (pen - x * 16 + 8) >> 4;
}
static int raw_w(const font *f, const char *s, int track) { return text16(f, 0, 0, s, 0, track, 0); }
/* b30: a page is drawn once per band, so a text line that lies outside the current band must cost nothing - not even the
 * character walk and the width measurement (that is what a whole page being measured ten times per frame costs). Only the
 * drawing entry points return early; the measuring ones (g_text_w / g_textb_w) must keep working. */
static inline int away(int ytop, const font *f) { return ytop >= cy1 + 6 || ytop + f->height + 4 <= cy0; }
int g_text_w(const font *f, const char *s) { return raw_w(f, tr(s), 0); }
int g_text(const font *f, int x, int y, const char *s, u32 c) { if (away(y, f)) return 0; return text16(f, x, y, tr(s), c, 0, 1); }
void g_text_r(const font *f, int xr, int y, const char *s, u32 c) { s = tr(s); if (away(y, f)) return; text16(f, xr - raw_w(f, s, 0), y, s, c, 0, 1); }
void g_text_c(const font *f, int xc, int y, const char *s, u32 c) { s = tr(s); if (away(y, f)) return; text16(f, xc - raw_w(f, s, 0) / 2, y, s, c, 0, 1); }
int g_textb(const font *f, int x, int y, const char *s, u32 c, int track) { int yt = y - f->ascent; if (away(yt, f)) return 0; return text16(f, x, yt, tr(s), c, track, 1); }
int g_textb_w(const font *f, const char *s, int track) { return raw_w(f, tr(s), track); }
static int textb_c(const font *f, int xc, int y, const char *s, u32 c, int track) { int w = raw_w(f, s, track); text16(f, xc - w / 2, y - f->ascent, s, c, track, 1); return w; }
int g_textb_c(const font *f, int xc, int y, const char *s, u32 c, int track) { s = tr(s); if (away(y - f->ascent, f)) return 0; return textb_c(f, xc, y, s, c, track); }
int g_textb_r(const font *f, int xr, int y, const char *s, u32 c, int track) { s = tr(s); if (away(y - f->ascent, f)) return 0; int w = raw_w(f, s, track); text16(f, xr - w, y - f->ascent, s, c, track, 1); return w; }
static const char *fit(const font *f, const char *s, int track, int maxw, char *buf, int n)
{
    if (raw_w(f, s, track) <= maxw) return s;
    int k = 0; while (s[k] && k < n - 5) { buf[k] = s[k]; k++; }
    if (s[k] && ((u8)s[k] & 0xc0) == 0x80) { while (k > 0 && ((u8)buf[k - 1] & 0xc0) == 0x80) k--; if (k > 0) k--; }   /* never cut inside a UTF-8 sequence */
    for (;;) {
        while (k > 0 && buf[k - 1] == ' ') k--;
        buf[k] = (char)0xe2; buf[k + 1] = (char)0x80; buf[k + 2] = (char)0xa6; buf[k + 3] = 0;   /* ellipsis */
        if (k == 0 || raw_w(f, buf, track) <= maxw) return buf;
        do k--; while (k > 0 && ((u8)buf[k] & 0xc0) == 0x80);
    }
}
/* phase 4: upper case of a translated text (ASCII, Latin-1, Latin Extended-A, Romanian, Cyrillic, Greek without tonos) */
static unsigned up_cp(unsigned c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c < 0x80) return c;
    if (c >= 0xe0 && c <= 0xfe && c != 0xf7) return c - 32;
    if (c == 0xff) return 0x178;
    if (c >= 0x100 && c <= 0x17f) { if (c == 0x131) return 'I'; if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e)) return (c & 1) ? c : c - 1; if (c == 0x138 || c == 0x149 || c == 0x17f) return c; return (c & 1) ? c - 1 : c; }
    if (c == 0x219 || c == 0x21b) return c - 1;
    if (c >= 0x430 && c <= 0x44f) return c - 0x20;
    if (c >= 0x450 && c <= 0x45f) return c - 0x50;
    if (c == 0x491) return 0x490;
    if (c == 0x3c2) return 0x3a3;
    if (c >= 0x3b1 && c <= 0x3c9) return c - 0x20;
    switch (c) { case 0x3ac: return 0x391; case 0x3ad: return 0x395; case 0x3ae: return 0x397; case 0x3af: return 0x399; case 0x3cc: return 0x39f; case 0x3cd: return 0x3a5; case 0x3ce: return 0x3a9; case 0x3ca: return 0x3aa; case 0x3cb: return 0x3ab; }
    return c;
}
void g_upper(char *d, const char *s, int n)
{
    int k = 0; s = tr(s);
    while (*s) { unsigned c = up_cp(next_cp(&s)); int need = c < 0x80 ? 1 : c < 0x800 ? 2 : 3; if (k + need >= n) break;
        if (need == 1) d[k++] = (char)c; else if (need == 2) { d[k++] = (char)(0xc0 | (c >> 6)); d[k++] = (char)(0x80 | (c & 63)); }
        else { d[k++] = (char)(0xe0 | (c >> 12)); d[k++] = (char)(0x80 | ((c >> 6) & 63)); d[k++] = (char)(0x80 | (c & 63)); } }
    d[k] = 0;
}
volatile u32 g_text_cut;                                              /* phase 4: how many texts were cut with an ellipsis (truncation checks) */
int g_textb_fit(const font *f, int x, int y, const char *s, u32 c, int track, int maxw) { char b[128]; s = tr(s); const char *t = fit(f, s, track, maxw, b, sizeof b); if (t != s) g_text_cut++; return text16(f, x, y - f->ascent, t, c, track, 1); }
int g_textb_cfit(const font *f, int xc, int y, const char *s, u32 c, int track, int maxw) { char b[128]; s = tr(s); const char *t = fit(f, s, track, maxw, b, sizeof b); if (t != s) g_text_cut++; return textb_c(f, xc, y, t, c, track); }
/* ---- icons: 4-bit rows ---- */
void g_icon(const icon *set, int id, int x, int y, u32 c)
{
    const icon *ic = &set[id]; const u8 *src = asset_blob + ic->off; int stride = (ic->w + 1) / 2;
    for (int j = 0; j < ic->h; j++) { int yy = y + j; if (yy < cy0 || yy >= cy1) continue; const u8 *r = src + j * stride;
        for (int i = 0; i < ic->w; i++) { int xx = x + i; u32 a = (i & 1) ? r[i >> 1] & 15 : r[i >> 1] >> 4; if (a && xx >= cx0 && xx < cx1) blend(ROW(yy) + xx, c, a * 17); } }
}
void g_icon_scaled(const icon *set, int id, int x, int y, int size, u32 c)
{
    const icon *ic = &set[id]; const u8 *src = asset_blob + ic->off; int stride = (ic->w + 1) / 2;
    for (int j = 0; j < size; j++) { int yy = y + j; if (yy < cy0 || yy >= cy1) continue;
        int sy8 = j * 256 * ic->h / size, sy = sy8 >> 8, fy = sy8 & 255; if (sy >= ic->h - 1) { sy = ic->h - 2; fy = 255; }
        for (int i = 0; i < size; i++) { int xx = x + i; if (xx < cx0 || xx >= cx1) continue;
            int sx8 = i * 256 * ic->w / size, sx = sx8 >> 8, fx = sx8 & 255; if (sx >= ic->w - 1) { sx = ic->w - 2; fx = 255; }
            #define PX(X, Y) ((u32)(((X) & 1) ? src[(Y) * stride + ((X) >> 1)] & 15 : src[(Y) * stride + ((X) >> 1)] >> 4))
            u32 a = (PX(sx, sy) * (256 - fx) + PX(sx + 1, sy) * fx) * (256 - fy) + (PX(sx, sy + 1) * (256 - fx) + PX(sx + 1, sy + 1) * fx) * fy;
            a = (a >> 16) * 17; if (a) blend(ROW(yy) + xx, c, a > 255 ? 255 : a); } }
}
/* ---- maths ---- */
int g_isqrt(u32 v) { if (!v) return 0; u32 r = 0, bit = 1u << ((31 - __builtin_clz(v)) & ~1); while (bit) { if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; } else r >>= 1; bit >>= 2; } return (int)r; }
static const short sin_q[65] = { 0,101,201,301,401,501,601,700,799,897,995,1092,1189,1285,1380,1474,1567,1660,1751,1842,1931,2019,2106,2191,2276,2359,2440,2520,
    2598,2675,2751,2824,2896,2967,3035,3102,3166,3229,3290,3349,3406,3461,3513,3564,3612,3659,3703,3745,3784,3822,3857,3889,3920,3948,3973,3996,4017,4036,4052,4065,4076,4085,4091,4095,4096 };
int g_sin(int a) { a &= 0xffff; int q = a >> 14, t = a & 0x3fff; if (q & 1) t = 0x4000 - t; int i = t >> 8, f = t & 255; int v = i >= 64 ? 4096 : sin_q[i] + (((sin_q[i + 1] - sin_q[i]) * f) >> 8); return q & 2 ? -v : v; }
int g_cos(int a) { return g_sin(a + 0x4000); }
/* ---- discs, rings, polygons (ports of the film OS shapes, 1/256 px coordinates) ---- */
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static void run(int y, int x0, int x1, u32 c) { u32 *p = ROW(y); if ((c >> 24) == 255) for (int x = x0; x < x1; x++) p[x] = c; else for (int x = x0; x < x1; x++) blend(p + x, c, 255); }
void g_disc(int cx8, int cy8, int r8, u32 c)
{
    if (r8 <= 0) return;
    int r16 = r8 >> 4;
    int y0 = clampi((cy8 - r8) >> 8, cy0, cy1), y1 = clampi((cy8 + r8 + 255) >> 8, cy0, cy1);
    int x0 = clampi((cx8 - r8) >> 8, cx0, cx1), x1 = clampi((cx8 + r8 + 255) >> 8, cx0, cx1);
    for (int y = y0; y < y1; y++) {
        int dy = ((y * 256 + 128) - cy8) >> 4, cx16 = cx8 >> 4, in = r16 - 8;
        int half = in > 0 && in * in > dy * dy ? g_isqrt((u32)(in * in - dy * dy)) : -1;
        int s0 = half >= 0 ? clampi((cx16 - half - 8 + 15) >> 4, x0, x1) : x1, s1 = half >= 0 ? clampi(((cx16 + half - 8) >> 4) + 1, s0, x1) : x1;
        int out = r16 + 8; if (out * out <= dy * dy) continue;
        int oh = g_isqrt((u32)(out * out - dy * dy));
        int xa = clampi(((cx16 - oh - 8) >> 4) - 1, x0, x1), xb = clampi(((cx16 + oh - 8) >> 4) + 2, xa, x1);
        for (int x = xa; x < xb; x++) {
            if (x == s0 && s1 > s0) { run(y, s0, s1, c); x = s1 - 1; continue; }
            int dx = ((x * 256 + 128) - cx8) >> 4, d = g_isqrt((u32)(dx * dx + dy * dy)) - r16;
            int a = clampi(128 - d * 16, 0, 256); if (a) blend(ROW(y) + x, c, a > 255 ? 255 : (u32)a);
        }
    }
}
void g_ring(int cx8, int cy8, int r8, int t8, u32 c)
{
    int ro = r8 + t8 / 2 + 256;
    int y0 = clampi((cy8 - ro) >> 8, cy0, cy1), y1 = clampi((cy8 + ro + 255) >> 8, cy0, cy1);
    int x0 = clampi((cx8 - ro) >> 8, cx0, cx1), x1 = clampi((cx8 + ro + 255) >> 8, cx0, cx1);
    int r16 = r8 >> 4, h16 = t8 >> 5, inner = r16 - h16 - 16, outer = r16 + h16 + 16;
    for (int y = y0; y < y1; y++) {
        int dy = ((y * 256 + 128) - cy8) >> 4; if (dy * dy >= outer * outer) continue;
        int ox = g_isqrt((u32)(outer * outer - dy * dy)), ix = inner > 0 && dy * dy < inner * inner ? g_isqrt((u32)(inner * inner - dy * dy)) : -1;
        int xa = clampi(((cx8 - ox * 16) >> 8) - 1, x0, x1), xb = clampi(((cx8 + ox * 16) >> 8) + 2, x0, x1);
        for (int x = xa; x < xb; x++) {
            int dx = ((x * 256 + 128) - cx8) >> 4;
            if (ix > 0 && dx > -ix && dx < ix) { x = clampi(((cx8 + ix * 16 - 128 + 255) >> 8) - 1, x, xb); continue; }
            int d = g_isqrt((u32)(dx * dx + dy * dy)) - r16; if (d < 0) d = -d;
            int a = clampi(128 - (d - h16) * 16, 0, 256); if (a) blend(ROW(y) + x, c, a > 255 ? 255 : (u32)a);
        }
    }
}
#define MAX_POLY 12
void g_convex(const int *xy8, int n, u32 c)
{
    if (n < 3 || n > MAX_POLY) return;
    long long area = 0;
    for (int i = 0; i < n; i++) { int j = (i + 1) % n; area += (long long)xy8[2 * i] * xy8[2 * j + 1] - (long long)xy8[2 * j] * xy8[2 * i + 1]; }
    int sgn = area > 0 ? 1 : -1;
    int nx[MAX_POLY], ny[MAX_POLY], nc[MAX_POLY], inv[MAX_POLY], ymin = 1 << 30, ymax = -(1 << 30), xmin = 1 << 30, xmax = -(1 << 30);
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n, ex = xy8[2 * j] - xy8[2 * i], ey = xy8[2 * j + 1] - xy8[2 * i + 1];
        int sh = ((ex < 0 ? -ex : ex) | (ey < 0 ? -ey : ey)) >= (1 << 19) ? 7 : 4;
        int len = g_isqrt((u32)((ex >> sh) * (ex >> sh) + (ey >> sh) * (ey >> sh))) << (sh - 4); if (!len) len = 1;
        nx[i] = sgn * (ey >> 4) * 4096 / len; ny[i] = -sgn * (ex >> 4) * 4096 / len;
        nc[i] = (int)(((long long)nx[i] * xy8[2 * i] + (long long)ny[i] * xy8[2 * i + 1]) >> 12);
        inv[i] = nx[i] ? (1 << 24) / nx[i] : 0;
        if (xy8[2 * i + 1] < ymin) ymin = xy8[2 * i + 1]; if (xy8[2 * i + 1] > ymax) ymax = xy8[2 * i + 1];
        if (xy8[2 * i] < xmin) xmin = xy8[2 * i]; if (xy8[2 * i] > xmax) xmax = xy8[2 * i];
    }
    int py0 = clampi((ymin >> 8) - 1, cy0, cy1), py1 = clampi((ymax >> 8) + 2, cy0, cy1), px0 = clampi((xmin >> 8) - 1, cx0, cx1), px1 = clampi((xmax >> 8) + 2, cx0, cx1);
    for (int y = py0; y < py1; y++) {
        int yc = y * 256 + 128, in0 = px0 * 256, in1 = px1 * 256, out0 = px0 * 256, out1 = px1 * 256, empty = 0, nosolid = 0;
        for (int i = 0; i < n; i++) {
            int base = (int)(((long long)ny[i] * yc) >> 12) - nc[i];
            if (!nx[i]) { if (base > 128) empty = 1; if (base > -128) nosolid = 1; continue; }
            int xa = (int)(((long long)(-128 - base) * inv[i]) >> 12), xb = (int)(((long long)(128 - base) * inv[i]) >> 12);
            if (nx[i] > 0) { if (xa < in1) in1 = xa; if (xb < out1) out1 = xb; } else { if (xa > in0) in0 = xa; if (xb > out0) out0 = xb; }
        }
        if (empty || out1 < out0) continue;
        if (nosolid) in1 = in0 - 1;
        int sx0 = clampi((out0 >> 8) - 1, px0, px1), sx1 = clampi((out1 >> 8) + 2, px0, px1), s0 = sx1, s1 = sx1;
        if (in1 > in0) { s0 = clampi((in0 + 255) >> 8, sx0, sx1); s1 = clampi(in1 >> 8, s0, sx1); }
        for (int x = sx0; x < sx1; x++) {
            if (x == s0 && s1 > s0) { run(y, s0, s1, c); x = s1 - 1; continue; }
            int xc = x * 256 + 128, dmax = -(1 << 30);
            for (int i = 0; i < n; i++) { int d = (int)((((long long)nx[i] * xc + (long long)ny[i] * yc) >> 12)) - nc[i]; if (d > dmax) dmax = d; }
            int a = clampi(128 - dmax, 0, 256); if (a) blend(ROW(y) + x, c, a > 255 ? 255 : (u32)a);
        }
    }
}
void g_line8(int x0, int y0, int x1, int y1, int w8, u32 c)
{
    int dx = (x1 - x0) >> 4, dy = (y1 - y0) >> 4, len = g_isqrt((u32)(dx * dx + dy * dy)); if (!len) return;
    int ox = -dy * (w8 / 2) / len, oy = dx * (w8 / 2) / len;
    int q[8] = { x0 + ox, y0 + oy, x1 + ox, y1 + oy, x1 - ox, y1 - oy, x0 - ox, y0 - oy };
    g_convex(q, 4, c);
}
void g_tri(int cx, int cy, int size, int dir, u32 c)
{
    static const int base[6] = { 1, 0, -1, -1, -1, 1 }; int pts[6];
    for (int i = 0; i < 3; i++) { int x = base[2 * i], y = base[2 * i + 1]; for (int k = 0; k < dir; k++) { int t = x; x = -y; y = t; }
        pts[2 * i] = cx * 256 + 128 + x * size * 128; pts[2 * i + 1] = cy * 256 + 128 + y * size * 128; }
    g_convex(pts, 3, c);
}
static void disc_small(int x, int y, int r2x, u32 c)      /* small anti-aliased dot, r2x = diameter in pixels */
{
    int r = (r2x + 1) / 2;
    for (int j = -r; j <= r; j++) for (int i = -r; i <= r; i++) {
        int n = 0, R = r2x * 2; R *= R;
        for (int sy = 0; sy < 2; sy++) for (int sx = 0; sx < 2; sx++) { int X = i * 4 + sx * 2 - 1, Y = j * 4 + sy * 2 - 1; if (X * X + Y * Y <= R) n++; }
        if (n) { int xx = x + i, yy = y + j; if (xx >= cx0 && xx < cx1 && yy >= cy0 && yy < cy1) blend(ROW(yy) + xx, c, (u32)n * 255 / 4); }
    }
}
void g_line(int x0, int y0, int x1, int y1, int thick, u32 c)
{
    int dx = x1 - x0, dy = y1 - y0, n = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
    int lo = (y0 < y1 ? y0 : y1) - thick, hi = (y0 > y1 ? y0 : y1) + thick; if (hi < cy0 || lo >= cy1) return;
    if (n == 0) { disc_small(x0, y0, thick, c); return; }
    for (int i = 0; i <= n; i++) disc_small(x0 + dx * i / n, y0 + dy * i / n, thick, c);
}
u32 g_band_hash(void) { u32 h = 0x811c9dc5u; const u32 *p = g_fb; for (int i = 0; i < SCR_W * bh; i++) h = (h ^ p[i]) * 0x01000193u + (h >> 15); return h; }
void g_present(u32 *o0, u32 *o1, int stride, int opaque_only)
{
    for (int y = by0; y < by0 + bh && y < SCR_H; y++) {
        const u32 *s = ROW(y); u32 *d0 = (u32 *)((u8 *)o0 + y * stride), *d1 = o1 ? (u32 *)((u8 *)o1 + y * stride) : 0;
        for (int x = 0; x < SCR_W; x++) {
            u32 c = s[x], a = c >> 24;
            if (a == 0) { d0[x] = 0; if (d1) d1[x] = 0; continue; }           /* the menu owns the whole screen: transparent = clear (peek showed the old menu through) */
            if (opaque_only) a = 255;
            u32 v = (c << 8) | a;                                               /* camera OSD word: 0xRRGGBBAA */
            d0[x] = v; if (d1) d1[x] = v;
        }
    }
}
