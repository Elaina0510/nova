/* s9menu.c -- Lumix S9-style settings menu for NOVA (pass eveS9UI). See s9menu.h and SPEC.md (geometry, colours, type).
 * Freestanding: gfx.c, natmenu.c, menu.c / pages.c tables, feat.c config. No libc, no float, no 64-bit division. */
#include "s9menu.h"
#include "i18n.h"
#include "natmenu.h"
#include "feat.h"
#include "ui.h"
/* phase 4: s9names.inc (Italian S9 names) is no longer compiled in: lang/it.txt carries it (gen/mkstrings.py, gen/mklang.py) */

/* ------------------------------------------------------------------ geometry (720x480; S9 manual art x 1.846, SPEC.md) */
#define LINE1_X   89          /* right edge of the main-tab column (3 px line), the selected tab "opens" through it */
#define BUMP_X    11
#define LINE2_X   164         /* right edge of the sub-tab column */
#define HDR_Y     42          /* header rule */
#define HDR_BASE  34          /* header text baseline */
#define BAR_X0    175
#define BAR_X1    704
#define LABEL_X   192
#define VAL_CX    657
#define SUB_CX    128
#define TAB_CX    51
#define POP_X0    462
#define POP_X1    712
#define SS_TOP    68          /* sub-screen rows (gui_animation1 / lut-library-03) */
#define SS_PITCH  57
#define SS_ROWS   6
#define MAXROWS   300
#define MAXSUBS   48
#define PAGE      8           /* rows per page */
#define NV_MAX    200
/* ------------------------------------------------------------------ colours (SPEC.md: real captures where available) */
#define C9_BG     RGB(0,0,0)
#define C9_TEXT   RGB(222,222,222)
#define C9_VAL    RGB(206,206,206)
#define C9_GREY   RGB(78,78,78)
#define C9_ICON   RGB(123,123,123)
/* build 3: selection colour = the S9 manual art yellow #F4D426 (SPEC.md §3) by default; the amber of the real S9 grab
 * (#FEB518) is an Interface option (s9_bar 1) */
static u32 c9_yel = RGB(244,212,38), c9_greysel = RGB(122,106,19);
#define C9_YEL    c9_yel
#define C9_INK    RGB(0,0,0)
#define C9_GREYSEL c9_greysel
#define C9_FRAME  RGB(236,236,236)
#define C9_SOFT   RGB(150,150,150)
#define C9_SHADE  RGB(16,16,16)
#define C9_TRACK  RGB(45,45,45)
#define C9_THUMB  RGB(222,222,222)
typedef struct { u32 icon, line, title; } tabcol;
static const tabcol COL_RED = { RGB(231,42,24), RGB(150,29,34), RGB(216,26,26) };
static const tabcol COL_BLUE = { RGB(48,126,194), RGB(28,69,155), RGB(70,145,206) };
static const tabcol COL_GREEN = { RGB(32,168,40), RGB(0,134,0), RGB(40,176,48) };
static const tabcol COL_NOVA = { RGB(150,100,240), RGB(92,58,160), RGB(160,116,246) };

int s9_enabled, s9_guide = 1, s9_bar;   /* build 3: s9_bar 0 = S9 yellow, 1 = amber */
static u32 refresh_at; static int my_dirty, opt_seen = -1; static int opt_sig(void);       /* build 3: My Menu / S9 options changed -> s9.* lines re-written in NOVA.CFG on close */
/* ------------------------------------------------------------------ model */
enum { RK_NAT, RK_NOVA, RK_FILM, RK_LUT, RK_OP, RK_MY };
enum { OP_ADD, OP_SORT, OP_DELETE, OP_DISPLAY };
typedef struct { u8 kind, wp, match; short ref; const char *name; } row_t;
typedef struct { u8 icon, pagenum, tab; short first, count; const char *name; } sub_t;
typedef struct { u8 icon; const tabcol *col; short first, count; const char *name, *name_it; u8 kind; } tab_t;
enum { TK_NAT, TK_NOVA, TK_MY };
static row_t rows[MAXROWS]; static int nrows;
static sub_t subs[MAXSUBS]; static int nsubs;
static tab_t tabs[8]; static int ntabs, tab_my = -1;
static const item *nv[NV_MAX]; static const page *nvpg[NV_MAX]; static int nnv;
static nm_mymenu my;
static int my_sub0, op_first = -1;             /* My Menu page sub-tabs (rebuilt), followed by "Edit My Menu" */
static row_t myrows[NM_MY_MAX];
/* ------------------------------------------------------------------ state */
enum { F_TAB, F_SUB, F_LIST };
enum { OV_NONE, OV_POPUP, OV_NUM, OV_HELP, OV_MSG, OV_CONFIRM, OV_SCREEN };
enum { SS_PAGE, SS_SORT, SS_DEL, SS_DELCHOICE };
enum { CF_NOVA, CF_MYDEL, CF_MYDELALL };
static int s_open, deleg, focus, cur_tab, cur_sub[8], cur_row[MAXSUBS], add_mode, native_item = -1, native_seen, s_changed;
static u32 now, last, native_t0, fade_t0, toast_t0, toast_ms, values_t;
static const char *toast_msg;
static int ov, ov_sel, ov_scroll, ov_n, ov_row, ov_t0;
static int num_val, num_orig; static const item *num_it;
static const char *msg_text; static char msg_buf[160];
static int cf_kind, cf_arg; static const item *cf_item; static char cf_text[160];
typedef struct { int kind; const page *pg; int sel, scroll, grab, grab_orig; const char *title; } sscreen;
static sscreen ss[4]; static int ssp = -1;
static spring sp_bar, sp_scroll; static int scroll_to;
static struct { int down, drag, x0, y0, lx, ly, start, zone, vel, id, kind, rep; u32 t0, lt, next; } tc;   /* touch pass: id/kind = target under the press, rep = held repeat fired */
/* per-sub cache (current sub): visible rows, labels, values */
#define VMAX 40
static int vis[VMAX], nvis, cache_sub = -1, cache_lang = -1;
static char lab[VMAX][64], val[VMAX][40]; static u8 labfit[VMAX], valkind[VMAX], grey[VMAX], chev[VMAX]; static short labw[VMAX], valw[VMAX];
static char hdr[64];
/* ------------------------------------------------------------------ small helpers */
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int s_len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int s_eq(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }
static int s_has(const char *s, const char *w) { for (; s && *s; s++) { int i = 0; while (w[i] && s[i] && (s[i] | 32) == (w[i] | 32)) i++; if (!w[i]) return 1; } return 0; }
static void s_cpy(char *d, const char *s, int n)
{
    int i = 0;
    if (s && n > 0) {
        while (s[i] && i < n - 1) { d[i] = s[i]; i++; }
        if (s[i] && ((u8)s[i] & 0xc0) == 0x80) { while (i > 0 && ((u8)d[i - 1] & 0xc0) == 0x80) i--; if (i > 0) i--; }
    }
    if (n > 0) d[i] = 0;
}
/* phase 4: texts are translated by tr() (i18n.c) inside txt(); the Italian S9 names (s9names.inc) and the Italian of the
 * former L2() pairs live in lang/it.txt now. L2 stays as a marker of the S9 menu's own texts (English only here). */
#define L2(en) (en)
static int nova_en(void) { return i18n_lang() == 1; }
static int pitch2(void) { return s9_guide ? 96 : 103; }                       /* row pitch in 1/2 px: 48 / 51.5 */
static int row0(void) { return s9_guide ? 47 : 54; }
static int list_bottom(void) { return s9_guide ? 434 : 480; }
static int row_top(int i) { return row0() + i * pitch2() / 2; }
static int bar_h(void) { return pitch2() / 2 - 2; }
static int label_base(void) { return s9_guide ? 33 : 35; }
static void utf8_cp(char *b, unsigned cp) { b[0] = (char)(0xe0 | (cp >> 12)); b[1] = (char)(0x80 | ((cp >> 6) & 63)); b[2] = (char)(0x80 | (cp & 63)); b[3] = 0; }
/* ------------------------------------------------------------------ text: F_S9L 1:1 through gfx.c, scaled variants here */
static int find_g(const font *f, unsigned cp)
{
    if (cp - 32u < (unsigned)f->n && f->cp[cp - 32u] == cp) return (int)(cp - 32u);
    for (int i = 0; i < f->n; i++) if (f->cp[i] == cp) return i;
    return -1;
}
static unsigned next_cp(const char **s)
{
    const u8 *p = (const u8 *)*s; unsigned c = *p++;
    if (c >= 0xf0 && p[0] && p[1] && p[2]) { c = ((c & 7) << 18) | ((p[0] & 63) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; }
    else if (c >= 0xe0 && p[0] && p[1]) { c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
    else if (c >= 0xc0 && p[0]) { c = ((c & 31) << 6) | (p[0] & 63); p += 1; }
    *s = (const char *)p; return c;
}
static int kern16(const font *f, int a, int b) { if (!f->kp) return 0; for (int i = f->ks[a]; i < f->ks[a + 1]; i++) if (f->kp[i].b == b) return f->kp[i].k; return 0; }
static u8 gbuf[64 * 48];
/* one glyph 1:1 (the F_S9* glyph data live in asset_blob_s9, not in gfx.c's asset_blob) */
static void glyph_1x(const glyph *g, const u8 *blob, int x, int ytop, u32 c)
{
    int cx0, cy0, cx1, cy1; g_getclip(&cx0, &cy0, &cx1, &cy1);
    int gx = x + g->bx, gy = ytop + g->by, w = g->w, h = g->h;
    if (!w || gy >= cy1 || gy + h <= cy0 || gx >= cx1 || gx + w <= cx0) return;
    const u8 *p = blob + g->off; int col = 0, row = 0;
    while (row < h) {
        int b = *p++, run, v;
        if (b & 0x80) { run = (b & 0x7f) + 1; col += run; while (col >= w) { col -= w; row++; } continue; }
        run = (b >> 4) + 1; v = b & 15;
        while (run--) { int yy = gy + row, xx = gx + col;
            if (yy >= cy0 && yy < cy1 && xx >= cx0 && xx < cx1) { u32 *d = g_row(yy) + xx; *d = v == 15 && (c >> 24) == 255 ? c : g_mix(*d, c, (u32)v * 17); }
            if (++col == w) { col = 0; row++; } }
    }
}
/* one glyph scaled by sx/256, sy/256 with an area filter (4-bit RLE decoded into gbuf) */
static void glyph_scaled(const glyph *g, const u8 *blob, int x16, int ytop, u32 c, int sx, int sy)
{
    if (!g->w || g->w > 64 || g->h > 48) return;
    int ox = (x16 + g->bx * sx / 16 + 8) >> 4, oy = ytop + g->by * sy / 256;
    int ow = (g->w * sx + 255) / 256 + 1, oh = (g->h * sy + 255) / 256 + 1;
    int cx0, cy0, cx1, cy1; g_getclip(&cx0, &cy0, &cx1, &cy1);
    if (oy >= cy1 || oy + oh <= cy0 || ox >= cx1 || ox + ow <= cx0) return;
    const u8 *p = blob + g->off; int n = g->w * g->h, k = 0;
    while (k < n) { int b = *p++; if (b & 0x80) { int r = (b & 0x7f) + 1; while (r-- && k < n) gbuf[k++] = 0; } else { int r = (b >> 4) + 1, v = b & 15; while (r-- && k < n) gbuf[k++] = (u8)v; } }
    int fx = g->bx * sx % 256; (void)fx;
    int inv_x = 65536 / sx, inv_y = 65536 / sy;                /* source px per output px, 1/256 */
    for (int j = 0; j < oh; j++) {
        int yy = oy + j; if (yy < cy0 || yy >= cy1) continue;
        int v0 = j * inv_y, v1 = v0 + inv_y; u32 *row = g_row(yy);
        for (int i = 0; i < ow; i++) {
            int xx = ox + i; if (xx < cx0 || xx >= cx1) continue;
            int u0 = i * inv_x, u1 = u0 + inv_x; u32 acc = 0;
            for (int sv = v0 >> 8; sv <= (v1 - 1) >> 8 && sv < g->h; sv++) {
                int wy = (sv + 1) * 256 < v1 ? (sv + 1) * 256 : v1; wy -= sv * 256 > v0 ? sv * 256 : v0; if (wy <= 0) continue;
                const u8 *src = gbuf + sv * g->w;
                for (int su = u0 >> 8; su <= (u1 - 1) >> 8 && su < g->w; su++) {
                    int wx = (su + 1) * 256 < u1 ? (su + 1) * 256 : u1; wx -= su * 256 > u0 ? su * 256 : u0; if (wx <= 0) continue;
                    acc += (u32)src[su] * (u32)wx * (u32)wy;
                }
            }
            u32 a = acc * 17 / ((u32)inv_x * (u32)inv_y); if (a > 255) a = 255;
            if (a) row[xx] = g_mix(row[xx], c, a);
        }
    }
}
/* text with the baseline at `base`; sx/sy in 1/256; track in 1/16 px. Returns the advance. draw = 0: measure only */
static int txt_raw(const font *f, int x, int base, const char *s, u32 c, int sx, int sy, int draw)
{
    int pen = x * 16, prev = -1, ytop = base - f->ascent * sy / 256;
    if (draw) { int cx0, cy0, cx1, cy1; g_getclip(&cx0, &cy0, &cx1, &cy1); if (ytop >= cy1 || ytop + f->height * sy / 256 + 4 <= cy0) draw = 0; }
    while (*s) {
        unsigned cp = next_cp(&s);
        if (!draw) { int a = i18n_adv16(f, cp); if (a) { pen += a * sx / 256; prev = -1; continue; } }
        int gi = find_g(f, cp); const u8 *blob = asset_blob_s9; const glyph *g;
        if (gi >= 0) g = &f->g[gi];
        else { g = i18n_glyph(f, cp, &blob); if (!g) { gi = '?' - 32 < f->n ? '?' - 32 : 0; g = &f->g[gi]; blob = asset_blob_s9; } }   /* phase 4: Cyrillic / Greek from the language's pack */
        if (prev >= 0 && gi >= 0) pen += kern16(f, prev, gi) * sx / 256;
        if (draw) { if (sx == 256 && sy == 256) glyph_1x(g, blob, (pen + 8) >> 4, ytop, c); else glyph_scaled(g, blob, pen, ytop, c, sx, sy); }
        pen += g->adv16 * sx / 256; prev = gi;
    }
    return (pen - x * 16 + 8) >> 4;
}
static int txt(const font *f, int x, int base, const char *s, u32 c, int sx, int sy, int draw) { return txt_raw(f, x, base, tr(s), c, sx, sy, draw); }
#define SX_COND 205            /* condensed: 0.80 */
#define SX_HDR  222            /* header: 0.867 -> cap 19 */
static int val_sx(const char *v) { return s_len(v) <= 3 ? 256 : SX_COND; }   /* S9: short values (3:2, ON) full width, longer ones condensed */
#define SX_SMALL 166           /* small print: 19 px face from the master by run-time scaling */
static int small(int x, int base, const char *t, u32 c) { return txt(&F_S9L, x, base, t, c, SX_SMALL, SX_SMALL, 1); }
static int small_w(const char *t) { return txt(&F_S9L, 0, 0, t, 0, SX_SMALL, SX_SMALL, 0); }
static void small_c(int xc, int base, const char *t, u32 c) { small(xc - small_w(t) / 2, base, t, c); }
static void small_r(int xr, int base, const char *t, u32 c) { small(xr - small_w(t), base, t, c); }
static int txt_fit(const font *f, int x, int base, const char *s, u32 c, int sx, int sy, int maxw)
{
    char b[128]; s = tr(s); int w = txt_raw(f, 0, 0, s, 0, sx, sy, 0);
    if (w <= maxw) return txt_raw(f, x, base, s, c, sx, sy, 1);
    extern volatile u32 g_text_cut; g_text_cut++;
    int k = 0; while (s[k] && k < 120) { b[k] = s[k]; k++; }
    if (s[k] && ((u8)s[k] & 0xc0) == 0x80) { while (k > 0 && ((u8)b[k - 1] & 0xc0) == 0x80) k--; if (k > 0) k--; }
    for (;;) { while (k > 0 && b[k - 1] == ' ') k--; b[k] = (char)0xe2; b[k + 1] = (char)0x80; b[k + 2] = (char)0xa6; b[k + 3] = 0;
        if (k == 0 || txt_raw(f, 0, 0, b, 0, sx, sy, 0) <= maxw) break; do k--; while (k > 0 && ((u8)b[k] & 0xc0) == 0x80); }
    return txt_raw(f, x, base, b, c, sx, sy, 1);
}
static void icon_draw(const font *f, int id, int cx, int cy, u32 c)
{
    char b[4]; utf8_cp(b, 0xE000u + (unsigned)id);
    const glyph *g = &f->g[id]; (void)g;
    txt(f, cx - f->g[id].adv16 / 32, cy - f->height / 2 + f->ascent, b, c, 256, 256, 1);
}
/* firmware pictograms are stored 24 px tall (the firmware's own units) and drawn at the S9 sizes */
static int picto_sc(const char *s)
{
    const char *p = s; int i = (int)next_cp(&p) - 0xE000; if (i < 0 || i >= S9_NPICTO) return 320;
    u16 g = s9_picto_code[i];
    if (g >= 0x73c && g <= 0x73e) return 427;                                                   /* metering: 40 px */
    if ((g >= 0xb03 && g <= 0xb17) || g == 0xcef || g == 0xcf5 || g == 0xcf6 || g == 0x14eb) return 427;   /* picture size */
    if ((g >= 0x6a7 && g <= 0x6a9) || g == 0x6dc || g == 0x6dd || (g >= 0x750 && g <= 0x752)) return 363;
    return 320;                                                                                  /* 30 px */
}
static int picto(int x, int cy, const char *s, u32 c, int draw) { int sc = picto_sc(s); return txt(&F_S9P, x, cy + 12 * sc / 256, s, c, sc, sc, draw); }
/* outline: straight edges as fills, only the corner boxes go through gfx.c's anti-aliased path (g_rframe walks w x h) */
static void frame9(int x, int y, int w, int h, int r, int t, u32 c)
{
    if (r < t) r = t;
    g_fill(x + r, y, w - 2 * r, t, c); g_fill(x + r, y + h - t, w - 2 * r, t, c); g_fill(x, y + r, t, h - 2 * r, c); g_fill(x + w - t, y + r, t, h - 2 * r, c);
    if (r == t) { g_fill(x, y, r, r, c); g_fill(x + w - r, y, r, r, c); g_fill(x, y + h - r, r, r, c); g_fill(x + w - r, y + h - r, r, r, c); return; }
    int cx0, cy0, cx1, cy1; g_getclip(&cx0, &cy0, &cx1, &cy1);
    int bx[4] = { x, x + w - r, x, x + w - r }, by[4] = { y, y, y + h - r, y + h - r };
    for (int k = 0; k < 4; k++) {
        int a0 = bx[k] > cx0 ? bx[k] : cx0, a1 = bx[k] + r < cx1 ? bx[k] + r : cx1, b0 = by[k] > cy0 ? by[k] : cy0, b1 = by[k] + r < cy1 ? by[k] + r : cy1;
        if (a1 <= a0 || b1 <= b0) continue;
        g_clip(a0, b0, a1 - a0, b1 - b0); g_rframe(x, y, w, h, r, t, c);
    }
    g_clip(cx0, cy0, cx1 - cx0, cy1 - cy0);
}
static int band_hit(int y0, int y1) { int a, b; g_rows(&a, &b); return y1 > a && y0 < b; }
/* ------------------------------------------------------------------ values */
static int picto_of(u16 glyph) { for (int i = 0; i < S9_NPICTO; i++) if (s9_picto_code[i] == glyph) return i; return -1; }
static const char *nova_value(const item *it, char *b)
{
    b[0] = 0;
    switch (it->type) {
    case IT_TOGGLE: return it->val && *it->val ? "ON" : "OFF";
    case IT_CHOICE: if (it->val && it->choices && *it->val >= 0 && *it->val < it->nch) return it->choices[*it->val]; return "";
    case IT_INT: if (it->val) { int k = fmt_int(b, *it->val); if (it->unit) { b[k] = 0; s_cat_raw(b, it->unit); } } return b;
    case IT_INFO: case IT_ACTION: case IT_SUB: return it->info ? it->info(it) : "";
    }
    return "";
}
static const char *onoff_it(const char *s)  /* firmware-style values stay as the camera shows them (glyphs are language-free) */
{ return s; }
/* native value: 1 = picto (b holds the code point string), 0 = text, -1 = none */
/* natm2: optimistic display of a committed value. The commit runs later in the UI task (nm_set -> job -> nm_poll); until it
 * has finished (and, for values read through the firmware's GUI-copy getter, until that copy shows it) the row shows the
 * value the user chose; on failure the real value comes back with the error message. */
static int opt_item = -1, opt_val, opt_done; static u32 opt_t0;
static int nat_value(int i, char *b, int max)
{
    b[0] = 0; int v = i == opt_item ? opt_val : nm_get(i); if (v < 0) return -1;
    const nm_value *x = nm_value_info(i, (u16)v); if (!x) return -1;
    int p = x->glyph != 0xffff ? picto_of(x->glyph) : -1;
    if (p >= 0) { utf8_cp(b, 0xE000u + (unsigned)p); return 1; }
    if (!x->text || x->text[0] == '?' || x->text[0] == '(') return -1;
    s_cpy(b, onoff_it(x->text), max); return 0;
}
static int nat_state(const row_t *r) { int s = nm_available(r->ref, r->wp); if (s < 0) s = nm_available(r->ref, r->wp ^ 1); return s; }
static const item *film_item(void) { for (int i = 0; i < nnv; i++) if (nv[i]->type == IT_SUB && nv[i]->sub && s_has(nv[i]->sub->title, "look")) return nv[i]; return 0; }
static void row_label(const row_t *r, char *b, int n)
{
    switch (r->kind) {
    case RK_NAT:
        if (!nova_en()) {                                       /* phase 4: an S9 name from the language file, else the firmware's own title */
            const char *t = r->match != 2 && r->name ? tr(r->name) : 0; if (t && t != r->name) { s_cpy(b, t, n); return; }
            if (i18n_wanted() == i18n_lang() && nm_title(r->ref, b, n) > 0) { for (int k = 0; b[k]; k++) if (b[k] == '\n') b[k] = ' '; return; } }
        if (r->name) { s_cpy(b, r->name, n); return; }
        nm_title(r->ref, b, n); return;
    case RK_NOVA: s_cpy(b, nv[r->ref]->label, n); return;
    case RK_FILM: s_cpy(b, L2("Film Simulation"), n); return;
    case RK_LUT: s_cpy(b, L2("Real Time LUT"), n); return;
    case RK_OP: { static const char *const en[] = { "Add", "Sorting", "Delete", "Display from My Menu" }; s_cpy(b, en[r->ref], n); return; }
    }
    b[0] = 0;
}
/* value of a row: kind 0 text, 1 picto, -1 none; *gr = greyed; *ch = chevron */
static int row_value(const row_t *r, char *b, int n, int *gr, int *ch)
{
    *gr = 0; *ch = 0; b[0] = 0;
    switch (r->kind) {
    case RK_NAT: { int s = nat_state(r); *gr = s == NM_ST_GREY; return nat_value(r->ref, b, n); }
    case RK_NOVA: { const item *it = nv[r->ref]; char t[24]; const char *v = nova_value(it, t); s_cpy(b, v, n);
        *gr = (it->flags & FL_RESEARCH) != 0; if (it->type == IT_SUB && !b[0]) *ch = 1; return b[0] ? 0 : -1; }
    case RK_FILM: { int f = cfg.look; if (f > 0 && f <= look_count()) s_cpy(b, look_get(f)->name, n); else s_cpy(b, "OFF", n); return 0; }
    case RK_LUT: { if (cfg.lut > 0 && cfg.lut <= n_luts) s_cpy(b, lut_name[cfg.lut - 1], n); else s_cpy(b, "OFF", n); return 0; }
    case RK_OP: if (r->ref == OP_DISPLAY) { s_cpy(b, my.flags & 1 ? "ON" : "OFF", n); return 0; } return -1;
    }
    return -1;
}
/* ------------------------------------------------------------------ building the tables */
static int icon_for(const char *tab, const char *name)
{
    if (s_eq(name, "Image Quality")) return S9S_IQ;
    if (s_eq(name, "Focus")) return S9S_FOCUS;
    if (s_eq(name, "Flash")) return S9S_FLASH;
    if (s_eq(name, "Others (Photo)")) return S9S_PHOTO_OTHER;
    if (s_eq(name, "Image Format")) return S9S_FILM;
    if (s_eq(name, "Audio")) return S9S_AUDIO;
    if (s_eq(name, "Others (Video)")) return S9S_VIDEO_OTHER;
    if (s_eq(name, "Focus/Shutter")) return S9S_AF;
    if (s_eq(name, "Operation")) return S9S_OPERATION;
    if (s_has(name, "(Photo)")) return S9S_MONITOR_PHOTO;
    if (s_has(name, "(Video)")) return S9S_MONITOR_VIDEO;
    if (s_has(name, "Lens")) return S9S_LENS;
    if (s_has(name, "Card")) return S9S_CARD;
    if (s_has(name, "Monitor")) return S9S_MONITOR;
    if (s_eq(name, "IN/OUT")) return S9S_INOUT;
    if (s_eq(name, "Setting")) return S9S_SETTING;
    if (s_eq(name, "Playback Mode")) return S9S_PB_MODE;
    if (s_eq(name, "Process Image")) return S9S_PB_PROCESS;
    if (s_has(name, "Delete Info")) return S9S_PB_INFO;
    if (s_eq(name, "Edit Image")) return S9S_PB_EDIT;
    if (s_eq(name, "Others")) return s_eq(tab, "Playback") ? S9S_PB_OTHER : S9S_SETUP_OTHER;
    return S9S_SETTING;
}
static int add_row(int kind, int ref, int wp, const char *name, int match)
{ if (nrows >= MAXROWS) return -1; row_t *r = &rows[nrows]; r->kind = (u8)kind; r->ref = (short)ref; r->wp = (u8)wp; r->name = name; r->match = (u8)match; return nrows++; }
static void add_sub(int tab, int icon, const char *name, int first, int count, int pagenum)
{ if (nsubs >= MAXSUBS) return; sub_t *s = &subs[nsubs++]; s->tab = (u8)tab; s->icon = (u8)icon; s->name = name; s->first = (short)first; s->count = (short)count; s->pagenum = (u8)pagenum; }
static int nv_add(const item *it, const page *pg) { if (nnv >= NV_MAX) return -1; nv[nnv] = it; nvpg[nnv] = pg; return nnv++; }
static u16 nova_key(const item *it) { u32 h = 5381; for (const char *s = it->label; *s; s++) h = h * 33 + (u8)*s; return (u16)(0x4000 | (h & 0x3fff)); }
static int skip_nova(const item *it) { return it->type == IT_HEADER; }
static void nova_page_rows(int tab, int icon, const char *name, const page *a, const page *b)
{
    int first = nrows;
    const page *pp[2] = { a, b };
    for (int k = 0; k < 2; k++) if (pp[k]) for (int i = 0; i < pp[k]->n; i++) { const item *it = &pp[k]->items[i]; if (skip_nova(it)) continue; int r = nv_add(it, pp[k]); if (r >= 0) add_row(RK_NOVA, r, 0, 0, 2); }
    add_sub(tab, icon, name, first, nrows - first, 0);
}
static void build_mymenu(void)
{
    nsubs = my_sub0; int t = tab_my;
    for (int k = 0; k < my.count;) { u16 key = my.key[k]; int ok = 0;          /* drop keys this firmware / NOVA build does not know */
        if (key & 0x4000 && !(key & 0x8000)) { for (int i = 0; i < nnv; i++) if (nova_key(nv[i]) == key) ok = 1; } else ok = nm_find(key) >= 0;
        if (ok) k++; else nm_my_del(&my, k); }
    int n = my.count;
    for (int k = 0; k < n; k++) {
        u16 key = my.key[k]; row_t *r = &myrows[k]; r->kind = RK_MY; r->ref = -1; r->wp = 0; r->name = 0; r->match = 2;
        if (key & 0x4000 && !(key & 0x8000)) { for (int i = 0; i < nnv; i++) if (nova_key(nv[i]) == key) { r->kind = RK_NOVA; r->ref = (short)i; break; } }
        else { int i = nm_find(key); if (i >= 0) { r->kind = RK_NAT; r->ref = (short)i; r->wp = 0;
            for (int j = 0; j < nrows; j++) if (rows[j].kind == RK_NAT && rows[j].ref == i) { r->name = rows[j].name; r->match = rows[j].match; r->wp = rows[j].wp; break; } } }
    }
    for (int p = 0; p < 3; p++) { int c = n - p * PAGE; if (c <= 0 && p > 0) break; if (c > PAGE) c = PAGE; if (c < 0) c = 0;
        add_sub(t, S9S_PAGE1 + p, p == 0 ? "Page 1" : p == 1 ? "Page 2" : "Page 3", -1 - p * PAGE, c, 0); }
    int first = nrows;
    if (op_first < 0) { op_first = first; for (int k = 0; k < 4; k++) add_row(RK_OP, k, 0, 0, 2); }
    add_sub(t, S9S_EDIT, "Edit My Menu", op_first, 4, 0);
    tabs[t].first = (short)my_sub0; tabs[t].count = (short)(nsubs - my_sub0);
    if (cur_sub[t] >= tabs[t].count) cur_sub[t] = tabs[t].count - 1;
    cache_sub = -1;
}
static const row_t *row_of(const sub_t *s, int i) { return s->first < 0 ? &myrows[-1 - s->first + i] : &rows[s->first + i]; }
static int sub_index(void) { return tabs[cur_tab].first + cur_sub[cur_tab]; }
/* build 3: NOVA items that the S9 / G9 keep in their own tabs (G9 ports: Min. Shutter Speed, ISO Auto limits, Exposure
 * Offset, Night Mode, Save/Restore Camera Setting, AF Point Scope, Fn assignment, Folder/File) are placed there as well
 * (they stay in the NOVA tab too). after = the S9 row they follow (0: end of the sub-tab); label = the pages.c item. */
typedef struct { const char *tab, *sub, *after, *label; } place_t;
static const place_t PLACE[] = {
#include "s9place.inc"
};
static const item *find_item(const page *const *pg, int np, const char *label)
{
    for (int i = 0; i < np; i++) for (int k = 0; k < pg[i]->n; k++) { const item *it = &pg[i]->items[k];
        if (it->type != IT_HEADER && s_eq(it->label, label)) return it;
        if (it->type == IT_SUB && it->sub) for (int m = 0; m < it->sub->n; m++) if (it->sub->items[m].type != IT_HEADER && s_eq(it->sub->items[m].label, label)) return &it->sub->items[m]; }
    return 0;
}
static const page *find_page_of(const page *const *pg, int np, const item *x)
{
    for (int i = 0; i < np; i++) for (int k = 0; k < pg[i]->n; k++) { const item *it = &pg[i]->items[k]; if (it == x) return pg[i];
        if (it->type == IT_SUB && it->sub) for (int m = 0; m < it->sub->n; m++) if (&it->sub->items[m] == x) return it->sub; }
    return 0;
}
static void place_nova(const page *const *pg, int np, const char *tab, const char *sub, const char *after, int at_end)
{
    for (unsigned k = 0; k < sizeof PLACE / sizeof PLACE[0]; k++) { const place_t *q = &PLACE[k];
        if (!q->label || !s_eq(q->tab, tab) || !s_eq(q->sub, sub)) continue;
        if (at_end ? q->after != 0 : !(after && q->after && s_eq(q->after, after))) continue;
        const item *it = find_item(pg, np, q->label); if (!it) continue;
        int r = nv_add(it, find_page_of(pg, np, it)); if (r >= 0) add_row(RK_NOVA, r, 0, 0, 2); }
}
void s9_init(void)
{
    nrows = nsubs = ntabs = nnv = 0; op_first = -1;
    int np = 0; const page *const *pg = menu_pages(&np);
    static const char *const tn[6][2] = { {"Photo","Foto"}, {"Video","Video"}, {"Custom","Personal."}, {"Setup","Setup"}, {"My Menu","Mio menu"}, {"Playback","Play"} };
    static const u8 ticon[6] = { S9T_PHOTO, S9T_VIDEO, S9T_CUSTOM, S9T_SETUP, S9T_MYMENU, S9T_PLAYBACK };
    static const u8 wantpage[6] = { 0, 9, 1, 2, 255, 3 };
    const tabcol *tcol[6] = { &COL_RED, &COL_RED, &COL_BLUE, &COL_BLUE, &COL_GREEN, &COL_GREEN };
    for (int t = 0; t < 6; t++) {
        if (t == 4) {                                     /* NOVA's own tab goes between Setup and My Menu */
            tab_t *T9 = &tabs[ntabs++]; T9->icon = S9T_NOVA; T9->col = &COL_NOVA; T9->name = "NOVA"; T9->name_it = "NOVA"; T9->kind = TK_NOVA; T9->first = (short)nsubs;
            int tl = -1, tv = -1, te = -1, tf = -1, to = -1, ti = -1, tt = -1, ta = -1;
            for (int i = 0; i < np; i++) { const char *x = pg[i]->title;
                if (tl < 0 && s_has(x, "look")) tl = i; else if (tv < 0 && s_has(x, "video")) tv = i; else if (te < 0 && s_has(x, "expo")) te = i;
                else if (tf < 0 && s_has(x, "focus")) tf = i; else if (to < 0 && s_has(x, "overlay")) to = i; else if (ti < 0 && (s_has(x, "interface") || s_has(x, "display"))) ti = i;
                else if (tt < 0 && s_has(x, "tool")) tt = i; else if (ta < 0 && s_has(x, "about")) ta = i; }
            int n0 = ntabs - 1;
            if (tl >= 0) {
                int first = nrows; add_row(RK_FILM, 0, 0, 0, 2);
                for (int i = 0; i < pg[tl]->n; i++) { const item *it = &pg[tl]->items[i]; if (skip_nova(it)) continue;
                    if (it->type == IT_SUB && it->sub && s_has(it->sub->title, "librar")) { nv_add(it, pg[tl]); continue; }
                    if (s_has(it->label, "LUT")) continue; int r = nv_add(it, pg[tl]); if (r >= 0) add_row(RK_NOVA, r, 0, 0, 2); }
                add_sub(n0, S9S_N_FILM, "Film Simulation", first, nrows - first, 0);
                first = nrows; add_row(RK_LUT, 0, 0, 0, 2);
                for (int i = 0; i < pg[tl]->n; i++) { const item *it = &pg[tl]->items[i]; if (it->type != IT_SUB && s_has(it->label, "LUT") && !skip_nova(it)) { int r = nv_add(it, pg[tl]); if (r >= 0) add_row(RK_NOVA, r, 0, 0, 2); } }
                add_sub(n0, S9S_N_LUT, "Real Time LUT", first, nrows - first, 0); }
            if (tv >= 0) nova_page_rows(n0, S9S_N_VIDEO, "Video", pg[tv], 0);
            if (te >= 0 || tf >= 0) nova_page_rows(n0, S9S_N_EXPO, te >= 0 && tf >= 0 ? "Exposure & Focus" : te >= 0 ? "Exposure" : "Focus", te >= 0 ? pg[te] : 0, te >= 0 && tf >= 0 ? pg[tf] : (te < 0 ? pg[tf] : 0));
            if (to >= 0) nova_page_rows(n0, S9S_N_OVERLAY, "Overlays", pg[to], 0);
            if (ti >= 0) nova_page_rows(n0, S9S_N_INTERFACE, "Interface", pg[ti], 0);
            if (tt >= 0 || ta >= 0) nova_page_rows(n0, S9S_N_TOOLS, "Tools", tt >= 0 ? pg[tt] : pg[ta], tt >= 0 && ta >= 0 ? pg[ta] : 0);
            T9->count = (short)(nsubs - T9->first);
        }
        tab_t *T9 = &tabs[ntabs]; T9->icon = ticon[t]; T9->col = tcol[t]; T9->name = tn[t][0]; T9->name_it = tn[t][1]; T9->first = (short)nsubs;
        T9->kind = t == 4 ? TK_MY : TK_NAT;
        if (t == 4) { tab_my = ntabs; my_sub0 = nsubs; ntabs++; continue; }       /* My Menu sub-tabs are built last (they follow all others) */
        const nm_s9_tab *st = 0; for (int k = 0; k < nm_s9_tab_count(); k++) if (s_eq(nm_s9_tabs[k].name, tn[t][0])) st = &nm_s9_tabs[k];
        if (st) for (int k = 0; k < st->count; k++) {
            const nm_s9_subtab *sb = &nm_s9_subtabs[st->first + k]; int first = nrows;
            for (int j = 0; j < sb->count; j++) { const nm_s9_row *r = &nm_s9_rows[sb->first + j]; int i = r->item, wp = 0;
                if (nm_items[i].page_idx[1] == wantpage[t]) wp = 1;
                add_row(RK_NAT, i, wp, r->name, r->match);
                place_nova(pg, np, tn[t][0], sb->name, r->name, 0); }
            place_nova(pg, np, tn[t][0], sb->name, 0, 1);                  /* build 3: NOVA rows placed at the end of this sub-tab */
            int cnt = nrows - first, split = t == 0 || t == 1;        /* Photo / Video: one numbered sub-tab per page ("Image Quality 1", "2") */
            if (split && cnt > PAGE) for (int p = 0; p * PAGE < cnt; p++) add_sub(ntabs, icon_for(tn[t][0], sb->name), sb->name, first + p * PAGE, cnt - p * PAGE > PAGE ? PAGE : cnt - p * PAGE, p + 1);
            else add_sub(ntabs, icon_for(tn[t][0], sb->name), sb->name, first, cnt, 0);
        }
        T9->count = (short)(nsubs - T9->first); ntabs++;
    }
    /* move My Menu's sub-tabs to the end of the table so they can be rebuilt */
    { int first = nsubs; my_sub0 = first; (void)first; }
    build_mymenu();
    cur_tab = 0; focus = F_LIST;
    if (opt_seen < 0) opt_seen = opt_sig();                     /* build 3 */
}
/* ------------------------------------------------------------------ cache of the current sub */
static const sub_t *csub(void) { return &subs[sub_index()]; }
static int npages(const sub_t *s) { int n = s == csub() ? nvis : s->count; return n > PAGE ? (n + PAGE - 1) / PAGE : 1; }
static void rebuild_cache(void)
{
    const sub_t *s = csub(); nvis = 0;
    for (int i = 0; i < s->count && nvis < VMAX; i++) {
        const row_t *r = row_of(s, i);
        if (r->kind == RK_NAT) { int st = nat_state(r); if (st == NM_ST_REMOVED || st == NM_ST_HIDDEN) continue; }
        vis[nvis++] = i;
    }
    int si = sub_index(); cur_row[si] = clampi(cur_row[si], 0, nvis ? nvis - 1 : 0);
    hdr[0] = 0; s_cpy(hdr, tr(s->name), 60);                                  /* phase 4: translated before the page number is appended */
    if (s->pagenum) { char d[4]; d[0] = ' '; d[1] = (char)('0' + s->pagenum); d[2] = 0; s_cat(hdr, d); }
    for (int k = 0; k < nvis; k++) {
        const row_t *r = row_of(s, vis[k]); int gr, ch;
        row_label(r, lab[k], 64);
        valkind[k] = (u8)(row_value(r, val[k], 40, &gr, &ch) + 1); grey[k] = (u8)gr; chev[k] = (u8)ch;
        if (r->kind == RK_NAT && nat_state(r) == NM_ST_GREY) grey[k] = 1;
        valw[k] = (short)(valkind[k] == 2 ? picto(0, 0, val[k], 0, 0) : valkind[k] == 1 ? txt(&F_S9L, 0, 0, val[k], 0, val_sx(val[k]), 256, 0) : 0);
        int vx0 = valkind[k] ? (valw[k] <= 80 ? VAL_CX - valw[k] / 2 : 698 - valw[k]) : (chev[k] ? 680 : 700);
        int maxw = vx0 - 14 - LABEL_X, w = txt(&F_S9L, 0, 0, lab[k], 0, 256, 256, 0);
        labw[k] = (short)maxw; labfit[k] = w <= maxw ? 0 : (txt(&F_S9L, 0, 0, lab[k], 0, SX_COND, 256, 0) <= maxw ? 1 : 2);
    }
    cache_sub = sub_index(); cache_lang = nm_language() ^ (int)(i18n_generation() << 8); values_t = now;
}
static void refresh_values(void)
{
    const sub_t *s = csub();
    for (int k = 0; k < nvis; k++) { const row_t *r = row_of(s, vis[k]); int gr, ch; char b[40];
        int vk = row_value(r, b, 40, &gr, &ch) + 1; if (r->kind == RK_NAT && nat_state(r) == NM_ST_GREY) gr = 1;
        if (vk != valkind[k] || !s_eq(b, val[k]) || gr != grey[k]) { cache_sub = -1; return; } }
    values_t = now;
}
static void need_cache(void) { if (cache_sub != sub_index() || cache_lang != (nm_language() ^ (int)(i18n_generation() << 8))) rebuild_cache(); }
static int sel_row(void) { return cur_row[sub_index()]; }
static void show_row(int snap)
{
    int r = sel_row(), page = r / PAGE, target = page * PAGE * pitch2() / 2;
    scroll_to = target; if (snap) { sp_scroll.x = target << 16; sp_scroll.v = 0; }
    int y = (row_top(r % PAGE) + page * PAGE * pitch2() / 2) << 16;
    if (snap) { sp_bar.x = y; sp_bar.v = 0; }
}
static void enter_sub(void) { need_cache(); show_row(1); fade_t0 = now; }
/* ------------------------------------------------------------------ open / close */
static void my_changed(void) { build_mymenu(); my_dirty = 1; }
int s9_is_open(void) { return s_open && native_item < 0; }
void s9_open(void)
{
    if (!ntabs) s9_init();
    s_open = 1; ov = OV_NONE; ssp = -1; tc.down = 0; deleg = 0; add_mode = 0; toast_msg = 0;
    nm_refresh();
    if (my.flags & 1 && my.count) { cur_tab = tab_my; cur_sub[tab_my] = 0; focus = F_LIST; }
    else { int mr = nm_find(0x0bb); if (mr >= 0 && nm_get(mr) == 0) { cur_tab = 0; for (int t = 0; t < 8; t++) cur_sub[t] = 0; for (int i = 0; i < MAXSUBS; i++) cur_row[i] = 0; } }   /* Menu Resume OFF */
    if (focus == F_TAB) focus = F_LIST;
    cache_sub = -1; enter_sub();
}
/* build 3: My Menu (and the S9 options) persist in NOVA.CFG without "Save settings": on close, if anything changed, the
 * file is read back, its s9.* lines are dropped and the current ones appended; every other line stays as it was (nothing
 * else of NOVA's state is saved behind the user's back). Runs in NOVA's task (file API), like feat_save. */
#define cfgbuf nova_scratch                             /* build 3: shared with feat.c (feat.h) */
static int opt_sig(void) { return s9_enabled | s9_guide << 1 | s9_bar << 2; }
int s9_persist(void) { return 0; }                     /* slim phase 2: NOVA.CFG is written automatically (feat.c), s9.* lines included */
void s9_cfg_defaults(void) { s9_enabled = 0; s9_guide = 1; s9_bar = 0; my.count = 0; my.flags = 0; if (ntabs) build_mymenu(); }
void s9_close(void)
{
    if (!s_open) return;
    s_open = 0; ov = OV_NONE; ssp = -1; add_mode = 0; opt_item = -1; refresh_at = 0;   /* natm2: the next open reads the real values */
    if (s_changed) { nm_close_native(); s_changed = 0; }      /* the menu-exit path re-applies deferred settings (native-menu-model.md 4.1) */
    s9_persist();
}
void s9_toast(const char *m, u32 ms) { toast_msg = m; toast_ms = ms; toast_t0 = now; }
void s9_back_from_nova(int closed) { deleg = 0; cache_sub = -1; fade_t0 = now; if (closed) s9_close(); }
/* ------------------------------------------------------------------ overlays */
static void msg(const char *m) { s_cpy(msg_buf, m, sizeof msg_buf); msg_text = msg_buf; ov = OV_MSG; ov_t0 = (int)now; }
static void err_msg(int e)
{
    if (e >= 0) return;
    if (e == NM_E_BUSY) msg(L2("Not available while recording"));
    else if (e == NM_E_UNAVAIL) msg(L2("This item cannot be set in the current mode"));
    else msg(L2("This function is not available"));
    int r = nm_last_reason();                                   /* natm: distinct reason code (map/natmenu-fix.md), logged in nm_diag */
    if (r > 0) { char t[12]; t[0] = ' '; t[1] = '('; t[2] = 'E'; int k = fmt_int(t + 3, r); t[3 + k] = ')'; t[4 + k] = 0;
        if (s_len(msg_buf) + 4 + k < (int)sizeof msg_buf) s_cat(msg_buf, t); }
}
static const row_t *cur_rowp(void) { need_cache(); if (!nvis) return 0; return row_of(csub(), vis[sel_row()]); }
/* pop-up list for a native list item or a NOVA toggle / choice */
static int pop_kind, pop_x0 = POP_X0; static const row_t *pop_r; static short pop_vals[64]; static u8 pop_grey[64];
static void popup_text(int k, char *b, int n, int *picto);
static void popup_open(const row_t *r, int screen_row)
{
    ov_n = 0; pop_r = r; ov_sel = 0;
    if (r->kind == RK_NAT) { const nm_item *it = &nm_items[r->ref]; int cur = nm_get(r->ref);
        for (int k = 0; k < it->val_count && ov_n < 64; k++) { const nm_value *v = nm_value_at(r->ref, k); int st = nm_value_available(r->ref, v->value);
            if (st == NM_ST_REMOVED || st == NM_ST_HIDDEN) continue; pop_vals[ov_n] = (short)v->value; pop_grey[ov_n] = st == NM_ST_GREY; if (v->value == cur) ov_sel = ov_n; ov_n++; } pop_kind = 0; }
    else if (r->kind == RK_OP) { pop_vals[0] = 1; pop_vals[1] = 0; pop_grey[0] = pop_grey[1] = 0; ov_n = 2; ov_sel = my.flags & 1 ? 0 : 1; pop_kind = 2; }
    else { const item *it = nv[r->ref]; pop_kind = 1;
        if (it->type == IT_TOGGLE) { pop_vals[0] = 1; pop_vals[1] = 0; pop_grey[0] = pop_grey[1] = 0; ov_n = 2; ov_sel = it->val && *it->val ? 0 : 1; }
        else for (int k = 0; k < it->nch && ov_n < 64; k++) { pop_vals[ov_n] = (short)k; pop_grey[ov_n] = 0; if (it->val && *it->val == k) ov_sel = ov_n; ov_n++; } }
    if (!ov_n) return;
    ov = OV_POPUP; ov_row = screen_row; ov_t0 = (int)now; ov_scroll = ov_sel > 7 ? ov_sel - 7 : 0;
    int mw = 0; for (int k = 0; k < ov_n; k++) { char b[48]; int pic; popup_text(k, b, 48, &pic); int w = pic ? picto(0, 0, b, 0, 0) : txt(&F_S9L, 0, 0, b, 0, val_sx(b), 256, 0); if (w > mw) mw = w; }
    pop_x0 = POP_X1 - (mw + 56 > POP_X1 - POP_X0 ? (mw + 56 > 440 ? 440 : mw + 56) : POP_X1 - POP_X0);   /* long NOVA choices widen the box to the left */
}
static void popup_text(int k, char *b, int n, int *picto)
{
    *picto = 0; b[0] = 0;
    if (pop_kind == 0) { const nm_value *x = nm_value_info(pop_r->ref, (u16)pop_vals[k]); if (!x) return;
        int p = x->glyph != 0xffff ? picto_of(x->glyph) : -1; if (p >= 0) { utf8_cp(b, 0xE000u + (unsigned)p); *picto = 1; return; }
        if (x->text && x->text[0] != '?' && x->text[0] != '(') s_cpy(b, x->text, n); else { char t[12]; t[0] = '#'; fmt_int(t + 1, x->value); s_cpy(b, t, n); } return; }
    if (pop_kind == 2 || nv[pop_r->ref]->type == IT_TOGGLE) { s_cpy(b, pop_vals[k] ? "ON" : "OFF", n); return; }
    s_cpy(b, nv[pop_r->ref]->choices[pop_vals[k]], n);
}
static void native_start(int i);
static void popup_commit(void)
{
    int k = ov_sel; ov = OV_NONE;
    if (k < 0 || k >= ov_n) return;
    if (pop_grey[k]) { if (pop_kind == 0) nm_note(NM_OP_SET, pop_r->ref, pop_vals[k], NM_R_VSTATE, 0, NM_ST_GREY); err_msg(NM_E_UNAVAIL); return; }
    if (pop_kind == 0) { const nm_value *x = nm_value_info(pop_r->ref, (u16)pop_vals[k]);
        /* natm: values whose commit opens a firmware screen (HDR / Snap Movie / Peaking "SET", Profile Setup, Face Recog. MEMORY,
         * Cust.Set Mem. C1..C3, Histogram ON, Guide Line custom): the firmware does it by committing the value in its sub-list,
         * so commit it the same way and hand the screen over (nm_open_native refuses plain list rows: the build that ran
         * on the camera sent "SET" there and always failed) */
        int opens = nm_value_opens_screen(pop_r->ref, (u16)pop_vals[k]) || (x && x->text && s_eq(x->text, "SET"));
        int r = nm_set(pop_r->ref, (u16)pop_vals[k]); if (r < 0) { err_msg(r); return; }
        s_changed = 1;
        if (opens) { native_item = pop_r->ref; native_seen = 0; native_t0 = now; ov = OV_NONE; return; }
        opt_item = pop_r->ref; opt_val = (u16)pop_vals[k]; opt_done = 0; opt_t0 = now;   /* natm2: shown at once, confirmed by nm_poll */
        nm_refresh(); refresh_at = 0; }
    else if (pop_kind == 2) { my.flags = (u8)((my.flags & ~1) | (pop_vals[k] ? 1 : 0)); my_dirty = 1; }
    else { const item *it = nv[pop_r->ref]; if (it->val) { *it->val = pop_vals[k]; if (it->changed) it->changed(it); } }
    cache_sub = -1;
}
static void num_open(const item *it, int screen_row) { num_it = it; num_val = num_orig = *it->val; ov = OV_NUM; ov_row = screen_row; ov_t0 = (int)now; }
static void num_step(int d)
{
    int st = num_it->step ? num_it->step : 1; num_val = clampi(num_val + d * st, num_it->min, num_it->max);
    if (*num_it->val != num_val) { *num_it->val = num_val; if (num_it->changed) num_it->changed(num_it); }      /* live, as the S9 adjust bars */
}
static void num_close(int ok) { if (!ok && *num_it->val != num_orig) { *num_it->val = num_orig; if (num_it->changed) num_it->changed(num_it); } ov = OV_NONE; cache_sub = -1; }
static void confirm(int kind, int arg, const item *it, const char *text) { cf_kind = kind; cf_arg = arg; cf_item = it; s_cpy(cf_text, text, sizeof cf_text); ov = OV_CONFIRM; ov_sel = 1; ov_t0 = (int)now; }
static void confirm_yes(void)
{
    ov = OV_NONE;
    if (cf_kind == CF_NOVA && cf_item && cf_item->changed) cf_item->changed(cf_item);
    if (cf_kind == CF_MYDEL) { nm_my_del(&my, cf_arg); my_changed(); if (ssp >= 0) { ss[ssp].sel = clampi(ss[ssp].sel, 0, my.count ? my.count - 1 : 0); if (!my.count) ssp = -1; } }
    if (cf_kind == CF_MYDELALL) { nm_my_clear(&my); my_changed(); ssp = -1; }
    cache_sub = -1;
}
/* sub-screens */
static void screen_push(int kind, const page *pg, const char *title)
{ if (ssp >= 3) return; ssp++; ss[ssp].kind = kind; ss[ssp].pg = pg; ss[ssp].sel = 0; ss[ssp].scroll = 0; ss[ssp].grab = -1; ss[ssp].title = title; ov = OV_SCREEN; ov_t0 = (int)now; }
static int screen_rows(const sscreen *s)
{
    if (s->kind == SS_PAGE) { int n = 0; for (int i = 0; i < s->pg->n; i++) if (s->pg->items[i].type != IT_HEADER) n++; return n; }
    if (s->kind == SS_DELCHOICE) return 2;
    return my.count;
}
static const item *screen_item(const sscreen *s, int k) { for (int i = 0, n = 0; i < s->pg->n; i++) if (s->pg->items[i].type != IT_HEADER) { if (n == k) return &s->pg->items[i]; n++; } return 0; }
static void my_label(int k, char *b, int n) { row_label(&myrows[k], b, n); }
/* ------------------------------------------------------------------ activation */
static void delegate(int what, const page *pg) { deleg = 1; ov = OV_NONE; menu_delegate(what, pg, s9_back_from_nova); }
static void nova_activate(const item *it, int screen_row, const page *pg)
{
    (void)pg;
    if (it->flags & FL_RESEARCH) { msg(L2("Not available yet")); return; }
    switch (it->type) {
    case IT_TOGGLE: case IT_CHOICE: { static row_t tmp; int i; for (i = 0; i < nnv && nv[i] != it; i++) {} if (i == nnv) return; tmp.kind = RK_NOVA; tmp.ref = (short)i; popup_open(&tmp, screen_row); } break;
    case IT_INT: if (it->val) num_open(it, screen_row); break;
    case IT_ACTION: if (it->flags & FL_DANGER || s_has(it->label, "restore") || s_has(it->label, "reset")) { char q[80]; s_cpy(q, it->label, 76); s_cat(q, "?"); confirm(CF_NOVA, 0, it, q); } else if (it->changed) { it->changed(it); cache_sub = -1; } break;
    case IT_SUB: if (!it->sub) break;
        if (s_has(it->sub->title, "librar")) { delegate(s_has(it->label, "LUT") ? 1 : 0, 0); break; }
        if (it->sub->side) delegate(2, it->sub); else screen_push(SS_PAGE, it->sub, it->sub->title); break;
    case IT_INFO: break;
    }
}
static void native_start(int i)
{
    int r = nm_items[i].cls == NM_C_ACTION ? nm_action(i) : nm_open_native(i);
    if (r < 0) { err_msg(r); return; }
    native_item = i; native_seen = 0; native_t0 = now; s_changed = 1; ov = OV_NONE;
}
static void activate_row(const row_t *r, int screen_row)
{
    if (!r) return;
    if (add_mode && r->kind != RK_OP) {                         /* My Menu > Add: register the row */
        u16 key = r->kind == RK_NAT ? nm_key(r->ref) : r->kind == RK_NOVA ? nova_key(nv[r->ref]) : 0;
        if (!key) { msg(L2("This item cannot be registered")); return; }
        int e = nm_my_add(&my, key); my_changed();   /* build 3: my_changed marks NOVA.CFG for the s9.* re-write on close */
        s9_toast(e == 0 ? L2("Registered in My Menu") : e == -2 ? L2("Already registered") : L2("My Menu is full (23 items)"), 1300);
        return; }
    switch (r->kind) {
    case RK_NAT: { int st = nat_state(r); const nm_item *it = &nm_items[r->ref];
        if (st == NM_ST_GREY || st == NM_ST_NOCURSOR) { nm_note(NM_OP_SET, r->ref, 0, NM_R_ROW, 0, st); err_msg(NM_E_UNAVAIL); return; }
        if (it->kind == NM_K_LIST && (it->cls == NM_C_PLAIN || it->cls == NM_C_APPLY)) {
            int cur = nm_get(r->ref); const nm_value *v = cur >= 0 ? nm_value_info(r->ref, (u16)cur) : 0;
            (void)v; popup_open(r, screen_row);
            /* values that are themselves editors (HDR SET, Zebra SET, Profile SET ...) go to the firmware after the choice: handled in popup_commit via nm_set error */
        } else native_start(r->ref);
    } break;
    case RK_NOVA: nova_activate(nv[r->ref], screen_row, nvpg[r->ref]); break;
    case RK_FILM: delegate(0, 0); break;
    case RK_LUT: delegate(1, 0); break;
    case RK_OP:
        if (r->ref == OP_ADD) { if (my.count >= NM_MY_MAX) { msg(L2("My Menu is full (23 items)")); break; } add_mode = 1; cur_tab = 0; focus = F_TAB; cache_sub = -1; enter_sub(); }
        else if (r->ref == OP_SORT) { if (my.count < 2) { msg(L2("Nothing to sort")); break; } screen_push(SS_SORT, 0, ("Sorting")); }
        else if (r->ref == OP_DELETE) { if (!my.count) { msg(L2("My Menu is empty")); break; } screen_push(SS_DELCHOICE, 0, ("Delete")); }
        else popup_open(r, screen_row);
        break;
    }
}
/* ------------------------------------------------------------------ keys */
static void move_row(int d)
{
    need_cache(); if (!nvis) return;
    int si = sub_index(); cur_row[si] = (cur_row[si] + d + nvis) % nvis; show_row(0);
}
static void move_sub(int d)
{
    int n = tabs[cur_tab].count; if (!n) return;
    cur_sub[cur_tab] = (cur_sub[cur_tab] + d + n) % n; cache_sub = -1; enter_sub();
}
static void move_tab(int d)
{
    for (int g = 0; g < ntabs; g++) { cur_tab = (cur_tab + d + ntabs) % ntabs; if (!(add_mode && cur_tab == tab_my) && tabs[cur_tab].count) break; }
    cache_sub = -1; enter_sub();
}
static void back(void)
{
    if (add_mode && focus != F_LIST) { add_mode = 0; cur_tab = tab_my; cur_sub[tab_my] = tabs[tab_my].count - 1; focus = F_LIST; cache_sub = -1; enter_sub(); return; }
    if (focus == F_LIST) focus = F_SUB; else if (focus == F_SUB) focus = F_TAB; else s9_close();
}
static void key_screen(u32 k)
{
    sscreen *s = &ss[ssp]; int n = screen_rows(s);
    if (k & (K_FN2 | K_LEFT)) { if (s->kind == SS_SORT && s->grab >= 0) { nm_my_move(&my, s->sel, s->grab_orig); s->sel = s->grab_orig; s->grab = -1; my_changed(); return; }
        if (--ssp < 0) ov = OV_NONE; cache_sub = -1; return; }
    if (k & (K_UP | K_DOWN)) { int d = k & K_UP ? -1 : 1; if (!n) return; int to = (s->sel + d + n) % n;
        if (s->kind == SS_SORT && s->grab >= 0) { nm_my_move(&my, s->sel, to); my_changed(); }
        s->sel = to; return; }
    if (k & (K_MENU | K_RIGHT)) {
        if (s->kind == SS_PAGE) { const item *it = screen_item(s, s->sel); if (it) nova_activate(it, s->sel % SS_ROWS, s->pg); }
        else if (s->kind == SS_SORT) { if (s->grab < 0) { s->grab = s->sel; s->grab_orig = s->sel; } else { s->grab = -1; s9_toast(L2("Order changed"), 900); } }
        else if (s->kind == SS_DEL) { char b[64]; my_label(s->sel, b, 64); (void)b; confirm(CF_MYDEL, s->sel, 0, L2("Delete this menu item?")); }
        else if (s->kind == SS_DELCHOICE) { if (s->sel == 0) { ss[ssp].kind = SS_DEL; ss[ssp].sel = 0; ss[ssp].title = ("Delete Item"); } else confirm(CF_MYDELALL, 0, 0, L2("Delete all My Menu items?")); }
    }
    if (k & K_DISP && s->kind == SS_PAGE) { const item *it = screen_item(s, s->sel); if (it && it->help) { s_cpy(msg_buf, it->help, sizeof msg_buf); ov_row = -1; ov = OV_HELP; } }
}
static int help_from_screen;
void s9_key(u32 k, u32 held)
{
    (void)held;
    if (!s_open || deleg) return;
    if (k & K_DIAL) k |= K_DOWN;                                  /* fw.c turns both dials into up/down; a raw dial bit scrolls down */
    if (k & K_HALF) { s9_close(); return; }
    switch (ov) {
    case OV_MSG: ov = ssp >= 0 ? OV_SCREEN : OV_NONE; return;
    case OV_HELP: if (k & (K_DISP | K_FN2 | K_MENU | K_LEFT)) ov = help_from_screen ? OV_SCREEN : OV_NONE; return;
    case OV_POPUP:
        if (k & K_UP) { ov_sel = (ov_sel + ov_n - 1) % ov_n; } if (k & K_DOWN) { ov_sel = (ov_sel + 1) % ov_n; }
        if (ov_sel < ov_scroll) ov_scroll = ov_sel; if (ov_sel > ov_scroll + 7) ov_scroll = ov_sel - 7;
        if (k & (K_MENU | K_RIGHT)) { popup_commit(); if (ssp >= 0 && ov == OV_NONE) ov = OV_SCREEN; }
        else if (k & (K_FN2 | K_LEFT)) ov = ssp >= 0 ? OV_SCREEN : OV_NONE;
        return;
    case OV_NUM:
        if (k & (K_UP | K_RIGHT)) num_step(1); if (k & (K_DOWN | K_LEFT)) num_step(-1);
        if (k & K_MENU) { num_close(1); if (ssp >= 0) ov = OV_SCREEN; } else if (k & K_FN2) { num_close(0); if (ssp >= 0) ov = OV_SCREEN; }
        return;
    case OV_CONFIRM:
        if (k & (K_UP | K_DOWN)) ov_sel ^= 1;
        if (k & K_MENU) { if (ov_sel == 0) confirm_yes(); else ov = OV_NONE; if (ov == OV_NONE && ssp >= 0) ov = OV_SCREEN; }
        else if (k & (K_FN2 | K_LEFT)) ov = ssp >= 0 ? OV_SCREEN : OV_NONE;
        return;
    case OV_SCREEN: help_from_screen = 1; key_screen(k); return;
    }
    help_from_screen = 0;
    if (k & K_FN2) { back(); return; }
    if (focus == F_TAB) {
        if (k & K_UP) move_tab(-1); if (k & K_DOWN) move_tab(1);
        if (k & (K_RIGHT | K_MENU)) focus = F_SUB;
    } else if (focus == F_SUB) {
        if (k & K_UP) move_sub(-1); if (k & K_DOWN) move_sub(1);
        if (k & (K_RIGHT | K_MENU)) { need_cache(); if (nvis) focus = F_LIST; }
        if (k & K_LEFT) focus = F_TAB;
    } else {
        if (k & K_UP) move_row(-1); if (k & K_DOWN) move_row(1);
        if (k & K_LEFT) focus = F_SUB;
        if (k & (K_RIGHT | K_MENU)) activate_row(cur_rowp(), sel_row() % PAGE);
        if (k & K_DISP) { const row_t *r = cur_rowp(); if (r) { msg_buf[0] = 0;
            if (r->kind == RK_NAT) nm_help(r->ref, msg_buf, sizeof msg_buf); else if (r->kind == RK_NOVA && nv[r->ref]->help) s_cpy(msg_buf, nv[r->ref]->help, sizeof msg_buf);
            else if (r->kind == RK_FILM) s_cpy(msg_buf, L2("Film stocks and looks on a shelf:\nload one, then fine-tune it"), sizeof msg_buf);
            else if (r->kind == RK_LUT) s_cpy(msg_buf, L2("Apply a 3D LUT in the camera's\nown colour stage"), sizeof msg_buf);
            if (msg_buf[0]) { ov = OV_HELP; ov_row = sel_row() % PAGE; ov_t0 = (int)now; } } }
    }
}
/* ------------------------------------------------------------------ touch
 * touch pass (night 4): the S9 geometry stays (rows 48 / 51.5 px, tab column 89 px, sub-tabs 54 px), the targets become
 * forgiving: s9_hits() registers them while the first band is drawn (same registry as NOVA's menu, ui.h), every column
 * is split half way between neighbours so no tap falls in a gap, a press within S9_SLOP px of a target still hits it,
 * a tap anywhere on a row opens it (the bar jumps to the row on press: the S9's own touch feedback), pop-up options reach
 * to the screen edge, the number pop-up repeats while held, drags scroll with inertia, a release off the target cancels. */
#define S9_SLOP 16
#define HS(t, i) ((t) << 12 | ((i) & 0xfff))
enum { S_TAB = 1, S_SUB, S_PG, S_ROW, S_BACK, S_SOFTDISP, S_SOFTSET, S_POP, S_POPOUT, S_NUM, S_CONF, S_DISMISS, S_SSROW, S_SSBACK };
static int tab_cy(int t) { int n = ntabs, p = n > 6 ? 51 : 57; return (n > 6 ? 84 : 95) + t * p; }
static int sub_pitch(void) { return 54; }
static int sub_cy(int k) { return 65 + k * sub_pitch(); }
static int pop_top(int n) { return clampi(row_top(ov_row) - 2, 46, list_bottom() - 4 - n * pitch2() / 2 - 16) + 8; }
static void s9_hits(void)
{
    int bot = s9_guide ? 424 : 430;
    if (ov == OV_MSG || ov == OV_HELP) { ui_hit(0, 0, 720, 480, HS(S_DISMISS, 0), HK_MODAL); return; }
    if (ov == OV_SCREEN || (ov != OV_NONE && ssp >= 0)) {
        if (ov == OV_SCREEN) { sscreen *sc = &ss[ssp]; int n = screen_rows(sc);
            for (int i = 0; i < SS_ROWS && sc->scroll + i < n; i++) ui_hit(0, SS_TOP + i * SS_PITCH, 720, SS_PITCH, HS(S_SSROW, sc->scroll + i), HK_LIST);
            ui_hit(0, 414, 110, 66, HS(S_SSBACK, 0), 0);
            if (sc->kind == SS_SORT) ui_hit(78, 414, 262, 66, HS(S_SOFTSET, 0), 0); }
    } else {
        int y = 46;
        for (int t = 0; t < ntabs; t++) { int y1 = t < ntabs - 1 ? (tab_cy(t) + tab_cy(t + 1)) / 2 : bot; ui_hit(0, y, LINE1_X + 3, y1 - y, HS(S_TAB, t), 0); y = y1; }
        if (focus != F_TAB || 1) { int n = tabs[cur_tab].count; y = HDR_Y;
            for (int k = 0; k < n; k++) { int y1 = k < n - 1 ? (sub_cy(k) + sub_cy(k + 1)) / 2 : (s9_guide ? bot : 480); ui_hit(LINE1_X + 3, y, LINE2_X + 4 - (LINE1_X + 3), y1 - y, HS(S_SUB, k), 0); y = y1; } }
        const sub_t *sb = csub(); int np = npages(sb);
        if (np > 1) for (int p = 0; p < np; p++) { int x1 = 708 - (np - 1 - p) * 61, x0 = x1 - 35; ui_hit(x0 - 13, 0, 61, row0(), HS(S_PG, p), 0); }
        need_cache(); int sc = sp_scroll.x >> 16, lb = list_bottom(), wb = row0() + PAGE * pitch2() / 2; if (wb > lb) wb = lb;
        for (int k = 0; k < nvis; k++) { int top = row_top(k % PAGE) + (k / PAGE) * PAGE * pitch2() / 2 - sc, y0 = top < row0() ? row0() : top, y1 = top + pitch2() / 2 > wb ? wb : top + pitch2() / 2;
            if (y1 - y0 > 6) ui_hit(LINE2_X + 4, y0, 720 - LINE2_X - 4, y1 - y0, HS(S_ROW, k), HK_LIST | (y1 - y0 < pitch2() / 2 - 1 ? HK_CLIPPED : 0)); }
        if (s9_guide) { if (ov == OV_NONE) { int x = 84; if (focus == F_LIST) { ui_hit(x - 6, bot, 178, 480 - bot, HS(S_SOFTDISP, 0), 0); x += 176; } ui_hit(x - 6, bot, (add_mode ? 230 : 190) + 12, 480 - bot, HS(S_SOFTSET, 0), 0); } }
        ui_hit(0, bot, s9_guide ? 78 : LINE1_X + 3, 480 - bot, HS(S_BACK, 0), 0);
    }
    if (ov == OV_POPUP || ov == OV_NUM) {
        int p2 = pitch2(), n = ov == OV_NUM ? 3 : (ov_n > 8 ? 8 : ov_n), top = pop_top(n), x0 = ov == OV_NUM ? POP_X0 : pop_x0;
        ui_hit(0, 0, 720, 480, HS(S_POPOUT, 0), HK_MODAL);
        for (int i = 0; i < n; i++) { int y0 = top + i * p2 / 2, y1 = top + (i + 1) * p2 / 2; if (i == 0) y0 -= 10; if (i == n - 1) y1 += 10;
            if (ov == OV_NUM) ui_hit(x0 - 30, y0, 720 - (x0 - 30), y1 - y0, HS(S_NUM, i), i != 1 ? HK_REPEAT : 0);
            else if (ov_scroll + i < ov_n) ui_hit(x0 - 30, y0, 720 - (x0 - 30), y1 - y0, HS(S_POP, ov_scroll + i), HK_LIST); }
    } else if (ov == OV_CONFIRM) {
        ui_hit(0, 0, 720, 480, HS(S_POPOUT, 0), HK_MODAL);
        ui_hit(138, 246, 444, 56, HS(S_CONF, 0), 0); ui_hit(138, 306, 444, 56, HS(S_CONF, 1), 0);
    }
}
static void fire9(int id)
{
    int t = id >> 12, i = id & 0xfff;
    switch (t) {
    case S_DISMISS: if (ov == OV_MSG) ov = ssp >= 0 ? OV_SCREEN : OV_NONE; else ov = help_from_screen ? OV_SCREEN : OV_NONE; break;
    case S_POPOUT: if (ov == OV_NUM) num_close(0); else ov = OV_NONE; if (ssp >= 0) ov = OV_SCREEN; break;
    case S_POP: ov_sel = clampi(i, 0, ov_n - 1); popup_commit(); if (ssp >= 0 && ov == OV_NONE) ov = OV_SCREEN; break;
    case S_NUM: if (i == 0) num_step(1); else if (i == 2) num_step(-1); else { num_close(1); if (ssp >= 0) ov = OV_SCREEN; } break;
    case S_CONF: ov_sel = i; s9_key(K_MENU, 0); break;
    case S_SSBACK: key_screen(K_FN2); break;
    case S_SSROW: { sscreen *sc = &ss[ssp]; if (i < screen_rows(sc)) { sc->sel = i; key_screen(K_MENU); } } break;
    case S_BACK: back(); break;
    case S_SOFTDISP: s9_key(K_DISP, 0); break;
    case S_SOFTSET: if (ov == OV_SCREEN) key_screen(K_MENU); else s9_key(focus == F_LIST || add_mode ? K_MENU : K_RIGHT, 0); break;
    case S_TAB: if (add_mode && i == tab_my) break; cur_tab = i; focus = F_SUB; cache_sub = -1; enter_sub(); break;
    case S_SUB: cur_sub[cur_tab] = i; cache_sub = -1; enter_sub(); need_cache(); focus = nvis ? F_LIST : F_SUB; break;
    case S_PG: cur_row[sub_index()] = i * PAGE; show_row(0); focus = F_LIST; break;
    case S_ROW: { need_cache(); if (i >= nvis) break; int si = sub_index(); cur_row[si] = i; focus = F_LIST; show_row(0); activate_row(cur_rowp(), i % PAGE); } break;
    }
}
void s9_touch(int x, int y, int state)
{
    if (!s_open || deleg) return;
    if (state == 1) { tc.down = 1; tc.drag = 0; tc.x0 = tc.lx = x; tc.y0 = tc.ly = y; tc.t0 = tc.lt = now; tc.vel = 0; tc.start = sp_scroll.x >> 16; tc.rep = 0; tc.next = now + 380;
        tc.zone = ov == OV_NONE && x > LINE2_X && y >= row0() && y < list_bottom() ? 1 : ov == OV_SCREEN ? 2 : ov == OV_POPUP ? 3 : 0; if (tc.zone == 2) tc.start = ss[ssp].scroll;
        tc.kind = 0; tc.id = ui_hit_find(x, y, S9_SLOP, &tc.kind);
        if ((tc.id >> 12) == S_ROW) { need_cache(); int k = tc.id & 0xfff; if (k < nvis) { cur_row[sub_index()] = k; focus = F_LIST; } }   /* the bar follows the finger (S9 behaviour) */
        if ((tc.id >> 12) == S_SSROW && ov == OV_SCREEN && ss[ssp].kind != SS_SORT) ss[ssp].sel = tc.id & 0xfff;
        if ((tc.id >> 12) == S_POP) ov_sel = tc.id & 0xfff;
        return; }
    if (!tc.down) return;
    if (state == 3) {
        int dy = y - tc.y0, dx = x - tc.x0; if (!tc.drag && (dy > 12 || dy < -12 || dx > 12 || dx < -12)) tc.drag = 1;
        if (tc.drag) { int dt = (int)(now - tc.lt); if (dt > 0) tc.vel = (tc.vel + (y - tc.ly) * 1000 / dt) / 2;
            if (tc.zone == 1) { need_cache(); int m = (npages(csub()) - 1) * PAGE * pitch2() / 2; int s = tc.start - dy; if (s < 0) s /= 3; if (s > m) s = m + (s - m) / 3; sp_scroll.x = s << 16; sp_scroll.v = 0; }
            if (tc.zone == 2) { sscreen *s = &ss[ssp]; int n = screen_rows(s), m = n > SS_ROWS ? n - SS_ROWS : 0; s->scroll = clampi(tc.start - dy / SS_PITCH, 0, m); if (s->sel < s->scroll) s->sel = s->scroll; if (s->sel >= s->scroll + SS_ROWS) s->sel = s->scroll + SS_ROWS - 1; }
            if (tc.zone == 3) { int m = ov_n > 8 ? ov_n - 8 : 0; ov_scroll = clampi(ov_scroll - (y - tc.ly) / 20, 0, m); } }
        tc.lx = x; tc.ly = y; tc.lt = now; return; }
    if (state != 2) return;
    tc.down = 0;
    if (tc.rep) return;
    if (!tc.drag || (tc.zone == 0 && x - tc.x0 <= 90)) { if (tc.id >= 0 && ui_hit_find(x, y, S9_SLOP, 0) == tc.id) fire9(tc.id); return; }   /* release off the target: nothing */
    if (tc.zone == 1) {                                          /* inertia, then snap to a page as the S9 list is paged */
        need_cache(); int pp = PAGE * pitch2() / 2, np = npages(csub());
        int s = (sp_scroll.x >> 16) - tc.vel * 22 / 100; int page = clampi((s + pp / 2) / pp, 0, np - 1);
        scroll_to = page * pp; int si = sub_index(); if (cur_row[si] / PAGE != page) cur_row[si] = page * PAGE;
        sp_bar.x = (row_top(cur_row[si] % PAGE) + page * pp) << 16;
    }
    if (tc.zone == 2) { sscreen *s = &ss[ssp]; int n = screen_rows(s), m = n > SS_ROWS ? n - SS_ROWS : 0; s->scroll = clampi(s->scroll - tc.vel / 4 / SS_PITCH, 0, m);   /* touch pass: a flick carries on */
        if (s->sel < s->scroll) s->sel = s->scroll; if (s->sel >= s->scroll + SS_ROWS) s->sel = s->scroll + SS_ROWS - 1; }
    if (tc.zone == 3) { int m = ov_n > 8 ? ov_n - 8 : 0; ov_scroll = clampi(ov_scroll - tc.vel / 4 / (pitch2() / 2), 0, m); }
    if (tc.zone == 0 && tc.x0 < 300 && x - tc.x0 > 90) back();      /* swipe right: back */
}
/* ------------------------------------------------------------------ tick */
static int anim;
void s9_tick(u32 t)
{
    int dt = (int)(t - last); if (dt < 0 || dt > 60) dt = 33; last = t; now = t;
    c9_yel = s9_bar ? RGB(254,181,24) : RGB(244,212,38); c9_greysel = s9_bar ? RGB(118,86,8) : RGB(122,106,19);   /* build 3 */
    if (s_open && native_item < 0) { int pi, pr = nm_poll(&pi);       /* natm: result of the last commit, checked in the UI task */
        if (pr == NM_E_SCREEN) { native_item = pi; native_seen = 0; native_t0 = t; ov = OV_NONE; opt_item = -1; }   /* it opened a firmware screen: hand over */
        else if (pr < 0) { err_msg(pr); cache_sub = -1; opt_item = -1; }
        else if (pr == 1) { opt_done = 1; cache_sub = -1; refresh_at = t + 300; if (!refresh_at) refresh_at = 1; }   /* natm2: committed: re-read now and once more */
        if (opt_item >= 0 && opt_done && (nm_items[opt_item].get_mode == NM_G_FIELD || nm_items[opt_item].get_mode == NM_G_MAP || nm_get(opt_item) == opt_val || t - opt_t0 > 4000)) { opt_item = -1; cache_sub = -1; }
        if (opt_item >= 0 && !opt_done && t - opt_t0 > 2500) { opt_item = -1; cache_sub = -1; } }   /* nm_poll reports a timeout at 1.5 s: never keep a guess */
    if (!s_open || deleg || native_item >= 0) { anim = 0; return; }
    if (tc.down && !tc.drag && (tc.kind & HK_REPEAT) && ov == OV_NUM && (int)(now - tc.next) >= 0) { fire9(tc.id); tc.rep = 1; tc.next = now + (now - tc.t0 < 1500 ? 110 : 45); }   /* touch pass: held arrows repeat */
    need_cache();
    if (refresh_at && (int)(now - refresh_at) >= 0) { refresh_at = 0; cache_sub = -1; }   /* build 3 */
    if (now - values_t > 400) refresh_values();
    if (cache_sub < 0) need_cache();
    int pp = PAGE * pitch2() / 2, r = sel_row();
    int bar_goal = (row_top(r % PAGE) + (r / PAGE) * pp) << 16;
    int m1 = spring_step(&sp_bar, bar_goal, dt, 900, 100);
    int m2 = (tc.down && tc.drag && tc.zone == 1) ? 1 : spring_step(&sp_scroll, scroll_to << 16, dt, 520, 100);
    if (!(tc.down && tc.drag) && scroll_to != (r / PAGE) * pp) scroll_to = (r / PAGE) * pp;
    anim = m1 | m2 | tc.down | (opt_item >= 0) | (refresh_at != 0) | (now - fade_t0 < 140) | (ov && now - (u32)ov_t0 < 160) | (toast_msg && now - toast_t0 < toast_ms + 50);
    if (toast_msg && now - toast_t0 > toast_ms) toast_msg = 0;
}
int s9_animating(void) { return s_open && !deleg && anim; }
/* ------------------------------------------------------------------ hand-over */
int s9_native_active(void) { return native_item >= 0; }
int s9_native_poll(u32 t)
{
    now = t;
    if (native_item < 0) return 0;
    int app = nm_native_app();
    if (app != 1 && app != 2) native_seen = 1;
    if ((native_seen && (app == 1 || app == 2)) || (!native_seen && t - native_t0 > 1500)) {
        if (!native_seen) { nm_note(NM_OP_OPEN, native_item, 0, NM_R_NOSCREEN, 0, app); native_item = -1; err_msg(NM_E_UI); return 1; }   /* natm: E23 */
        if (app == 2) nm_close_native();                      /* night 4 (disp): the firmware's menu is never kept behind NOVA any more: leave it, NOVA takes over */
        nm_refresh(); native_item = -1; cache_sub = -1; fade_t0 = t; return 1;
    }
    return 0;
}
/* ------------------------------------------------------------------ drawing */
static void vline(int x, int y0, int y1, int w, u32 c) { if (y1 > y0) g_fill(x, y0, w, y1 - y0, c); }
static void hline(int x0, int x1, int y, int h, u32 c) { if (x1 > x0) g_fill(x0, y, x1 - x0, h, c); }
static void draw_tabs(void)
{
    const tab_t *T9 = &tabs[cur_tab]; int ct = tab_cy(cur_tab), top = ct - 32, bot = ct + 30;
    u32 lc = focus == F_TAB ? C9_YEL : T9->col->line;
    vline(LINE1_X, 0, top, 3, lc); hline(BUMP_X, LINE1_X + 3, top, 3, lc); vline(BUMP_X, top, bot + 3, 3, lc); hline(BUMP_X, LINE1_X + 3, bot, 3, lc); vline(LINE1_X, bot, 480, 3, lc);
    for (int t = 0; t < ntabs; t++) { int cy = tab_cy(t); if (!band_hit(cy - 20, cy + 20)) continue;
        u32 c = t == cur_tab ? tabs[t].col->icon : (add_mode && t == tab_my ? RGB(50,50,50) : C9_ICON);
        icon_draw(&F_S9IT, tabs[t].icon, TAB_CX + 1, cy, c); }
    /* back soft key (touch) */
    if (!s9_guide && band_hit(430, 478)) { frame9(14, 432, 60, 44, 6, 2, C9_SOFT); icon_draw(&F_S9IB, 0, 44, 454, C9_TEXT); }
}
static void draw_subs(void)
{
    const tab_t *T9 = &tabs[cur_tab]; u32 lc = focus == F_SUB ? C9_YEL : T9->col->line;
    if (focus != F_TAB) { vline(LINE2_X, HDR_Y, 480, 3, lc); hline(LINE2_X, 720, HDR_Y, 2, lc); }   /* S9 art: no list frame while the main tabs have the cursor */
    for (int k = 0; k < T9->count; k++) { int cy = sub_cy(k); if (!band_hit(cy - 22, cy + 22)) continue;
        const sub_t *s = &subs[T9->first + k]; int sel = k == cur_sub[cur_tab];
        if (sel && focus == F_SUB) { g_fill(SUB_CX - 25, cy - 21, 50, 42, C9_YEL); icon_draw(&F_S9IS, s->icon, SUB_CX, cy, C9_INK); }
        else icon_draw(&F_S9IS, s->icon, SUB_CX, cy, sel ? (focus == F_TAB ? C9_YEL : T9->col->icon) : C9_ICON); }
}
static void draw_header(void)
{
    if (!band_hit(0, HDR_Y)) return;
    const sub_t *s = csub(); u32 c = focus == F_SUB ? C9_YEL : C9_TEXT;
    txt_fit(&F_S9L, 170, HDR_BASE, hdr, c, SX_HDR, SX_HDR, 380);
    int np = npages(s), cp = sel_row() / PAGE;
    if (add_mode) { const char *t = L2("Add to My Menu"); int w = txt(&F_S9L, 0, 0, t, 0, 180, 180, 0); txt(&F_S9L, 712 - w - (np > 1 ? np * 61 : 0), HDR_BASE - 1, t, COL_GREEN.title, 180, 180, 1); }
    if (np > 1) for (int p = 0; p < np; p++) { int x1 = 708 - (np - 1 - p) * 61, x0 = x1 - 35; char d[3]; d[0] = (char)('1' + p); d[1] = 0;
        if (p == cp) { g_fill(x0, 6, 35, 32, tabs[cur_tab].col->line); small_c(x0 + 18, 30, d, RGB(255,255,255)); }
        else { frame9(x0, 6, 35, 32, 0, 2, C9_ICON); small_c(x0 + 18, 30, d, C9_ICON); } }
}
static void draw_value(int k, int top, u32 c)
{
    if (!valkind[k]) { if (chev[k]) txt(&F_S9L, 684, top + label_base(), "\xe2\x80\xba", c, 256, 256, 1); return; }
    int w = valw[k], x = w <= 80 ? VAL_CX - w / 2 : 698 - w;
    if (valkind[k] == 2) picto(x, top + pitch2() / 4, val[k], c, 1);
    else txt(&F_S9L, x, top + label_base(), val[k], c, val_sx(val[k]), 256, 1);
}
static void draw_list(void)
{
    need_cache();
    int sc = sp_scroll.x >> 16, lb = list_bottom();
    int wb = row0() + PAGE * pitch2() / 2; if (wb > lb) wb = lb;           /* one page window: the S9 never shows part of the next page */
    g_clip(LINE2_X + 3, HDR_Y + 2, 720 - LINE2_X - 3, wb - HDR_Y - 2);
    int bar = sp_bar.x >> 16;
    if (focus == F_LIST && nvis && band_hit(bar - sc, bar - sc + bar_h() + 2)) g_fill(BAR_X0, bar - sc + 1, BAR_X1 - BAR_X0, bar_h(), C9_YEL);
    for (int k = 0; k < nvis; k++) {
        int top = row_top(k % PAGE) + (k / PAGE) * PAGE * pitch2() / 2 - sc;
        if (top > lb || top + pitch2() / 2 < HDR_Y) continue;
        if (!band_hit(top, top + pitch2() / 2)) continue;
        int sel = k == sel_row(), onbar = sel && focus == F_LIST && (bar - sc) == top;
        int inbar = sel && focus == F_LIST && bar - sc < top + pitch2() / 4 && bar - sc > top - pitch2() / 4;
        u32 lc, vc;
        if (inbar) { lc = vc = grey[k] ? C9_GREYSEL : C9_INK; }
        else if (grey[k]) { lc = vc = C9_GREY; }
        else { lc = sel && focus != F_LIST ? C9_YEL : C9_TEXT; vc = C9_VAL; }
        (void)onbar;
        if (add_mode) { const row_t *r = row_of(csub(), vis[k]); u16 key = r->kind == RK_NAT ? nm_key(r->ref) : r->kind == RK_NOVA ? nova_key(nv[r->ref]) : 0;
            for (int m = 0; m < my.count; m++) if (key && my.key[m] == key) { small(LABEL_X - 19, top + label_base() - 2, "\xe2\x9c\x93", inbar ? C9_INK : COL_GREEN.title); break; } }
        int base = top + label_base(), maxw = labw[k];
        if (labfit[k] == 0) txt(&F_S9L, LABEL_X, base, lab[k], lc, 256, 256, 1);
        else txt_fit(&F_S9L, LABEL_X, base, lab[k], lc, labfit[k] == 1 ? SX_COND : 180, 256, maxw);
        draw_value(k, top, vc);
    }
    if (!nvis && band_hit(200, 260)) { const char *t = tabs[cur_tab].kind == TK_MY ? L2("No menu registered") : L2("No items"); txt(&F_S9L, LABEL_X, 236, t, C9_GREY, 256, 256, 1); }
    g_noclip();
    int ft = (int)(now - fade_t0); if (ft >= 0 && ft < 140) g_dim(LINE2_X + 3, HDR_Y + 2, 720 - LINE2_X - 3, lb - HDR_Y - 2, 96 + 160 * ft / 140);
}
static void softkey(int x, int y, int w, int h, const char *k, const char *label)
{
    if (!band_hit(y, y + h)) return;
    frame9(x, y, w, h, 6, 2, C9_SOFT);
    int tx = x + 10;
    if (!k) { icon_draw(&F_S9IB, 0, x + w / 2, y + h / 2, C9_TEXT); return; }
    tx += small(tx, y + h / 2 + 7, k, C9_TEXT) + 6;
    txt(&F_S9L, tx, y + h / 2 + 9, label, C9_TEXT, 205, 205, 1);
}
static void draw_guide(void)
{
    if (!s9_guide || !band_hit(436, 480)) return;
    softkey(8, 436, 66, 42, 0, 0);
    if (ov == OV_NONE) {
        int x = 84;
        if (focus == F_LIST) { softkey(x, 436, 166, 42, "DISP.", L2("Help")); x += 176; }
        if (add_mode) softkey(x, 436, 230, 42, "MENU/SET", L2("Register"));
        else if (focus == F_LIST) softkey(x, 436, 190, 42, "MENU/SET", L2("Set"));
        else softkey(x, 436, 190, 42, "\xe2\x96\xb6", L2("Enter"));
    } else if (ov == OV_POPUP || ov == OV_NUM || ov == OV_CONFIRM) softkey(84, 436, 190, 42, "MENU/SET", L2("Set"));
}
static void scrollbar(int x, int y, int h, int first, int vis_n, int total)
{
    if (total <= vis_n || !band_hit(y, y + h)) return;
    g_rrect(x, y, 7, h, 3, C9_TRACK);
    int th = h * vis_n / total; if (th < 24) th = 24; int ty = y + (h - th) * first / (total - vis_n);
    g_rrect(x, ty, 7, th, 3, C9_THUMB);
}
static int ease_in(int t, int d) { if (t >= d) return 4096; if (t < 0) return 0; return ease_out(clamp12(t, d)); }
static void draw_popup(void)
{
    int p2 = pitch2(), ph = p2 / 2, n = ov == OV_NUM ? 3 : (ov_n > 8 ? 8 : ov_n);
    int h = n * ph + 16, top = clampi(row_top(ov_row) - 2, 46, list_bottom() - 4 - h);
    int e = ease_in((int)now - ov_t0, 120), dx = (4096 - e) * 24 / 4096;
    g_dim(0, 0, 720, 480, 44);
    int x0 = (ov == OV_NUM ? POP_X0 : pop_x0) + dx, w = POP_X1 - (ov == OV_NUM ? POP_X0 : pop_x0);
    if (!band_hit(top, top + h)) return;
    g_rrect(x0, top, w, h, 14, C9_BG); frame9(x0, top, w, h, 14, 2, RGB(255,255,255)); frame9(x0 + 5, top + 5, w - 10, h - 10, 10, 2, RGB(255,255,255));   /* S9: double white frame */
    if (ov == OV_NUM) {
        char b[24]; int k = fmt_int(b, num_val); if (num_it->unit) { b[k] = 0; s_cat(b, num_it->unit); }
        int cy = top + 8;
        g_tri(x0 + w / 2, cy + ph / 2, 9, 3, C9_TEXT);
        g_fill(x0 + 8, cy + ph + 1, w - 16, ph - 2, C9_YEL); int tw = txt(&F_S9L, 0, 0, b, 0, 256, 256, 0); txt(&F_S9L, x0 + w / 2 - tw / 2, cy + ph + label_base(), b, C9_INK, 256, 256, 1);
        g_tri(x0 + w / 2, cy + 2 * ph + ph / 2, 9, 1, C9_TEXT);
        return;
    }
    for (int i = 0; i < n; i++) {
        int k = ov_scroll + i, y = top + 8 + i * ph; if (k >= ov_n) break; if (!band_hit(y, y + ph)) continue;
        char b[48]; int isp; popup_text(k, b, 48, &isp);
        int sel = k == ov_sel; u32 c = pop_grey[k] ? (sel ? C9_GREYSEL : C9_GREY) : sel ? C9_INK : C9_TEXT;
        if (sel) g_fill(x0 + 10, y + 1, w - (ov_n > 8 ? 30 : 20), ph - 2, C9_YEL);
        if (isp) { int tw = picto(0, 0, b, 0, 0); picto(x0 + (w - (ov_n > 8 ? 10 : 0)) / 2 - tw / 2, y + ph / 2, b, c, 1); }
        else { int sx = val_sx(b), tw = txt(&F_S9L, 0, 0, b, 0, sx, 256, 0); if (tw > w - 30) tw = w - 30; txt_fit(&F_S9L, x0 + (w - (ov_n > 8 ? 10 : 0)) / 2 - tw / 2, y + label_base(), b, c, sx, 256, w - 30); }
    }
    scrollbar(x0 + w - 16, top + 10, h - 20, ov_scroll, 8, ov_n);
}
static int wrap_lines(const char *s, int maxw, int sx, const char **starts, int *lens, int maxl)
{
    int n = 0; const char *p = s;
    while (*p && n < maxl) {
        const char *line = p, *brk = 0; char t[160]; int k = 0;
        while (*p && *p != '\n') {
            const char *q = p; unsigned cp = next_cp(&q); int cl = (int)(q - p);
            if (k + cl > 154) break;
            for (int j = 0; j < cl; j++) t[k + j] = p[j];
            t[k + cl] = 0;
            if (*p == ' ') brk = p;
            if (k > 0 && txt_raw(&F_S9L, 0, 0, t, 0, sx, sx, 0) > maxw) {
                if (brk && cp < 0x2e80) p = brk;
                break;
            }
            k += cl; p = q;
        }
        if (p == line && *p && *p != '\n') { const char *q = p; next_cp(&q); p = q; }
        starts[n] = line; lens[n] = (int)(p - line); n++;
        if (*p == ' ' || *p == '\n') p++;
    }
    return n;
}
static void draw_lines(const char *s, int x, int y, int maxw, int lh, u32 c, int centre, int sx)
{
    const char *st[8]; int ln[8]; s = tr(s); int n = wrap_lines(s, maxw, sx, st, ln, 8);
    for (int i = 0; i < n; i++) { char t[160]; int k = 0; for (; k < ln[i] && k < 159; k++) t[k] = st[i][k]; t[k] = 0;
        int w = centre ? txt_raw(&F_S9L, 0, 0, t, 0, sx, sx, 0) : 0; txt_raw(&F_S9L, centre ? x - w / 2 : x, y + i * lh, t, c, sx, sx, 1); }
}
static void draw_help(void)
{
    int x0 = 258, x1 = 704, h = 208, rt = ov_row >= 0 ? row_top(ov_row) : 100, y0 = rt + pitch2() / 2 + 2;
    if (help_from_screen) y0 = 260;
    if (y0 + h > 478) y0 = rt - 2 - h;
    if (y0 < 46) y0 = 46;
    if (!band_hit(y0, y0 + h)) return;
    g_fill(x0, y0, x1 - x0, h, C9_BG); frame9(x0, y0, x1 - x0, h, 0, 2, C9_FRAME);
    draw_lines(msg_buf, x0 + 12, y0 + 38, x1 - x0 - 24, 42, C9_TEXT, 0, 256);
    frame9(x1 - 86, y0 + h - 34, 80, 28, 0, 2, C9_FRAME); small(x1 - 80, y0 + h - 13, "DISP.", C9_TEXT);
    g_line(x1 - 26, y0 + h - 27, x1 - 14, y0 + h - 13, 2, C9_TEXT); g_line(x1 - 26, y0 + h - 13, x1 - 14, y0 + h - 27, 2, C9_TEXT);
}
static void draw_box(const char *text, int with_options)
{
    int x0 = 138, x1 = 582, y0 = with_options ? 100 : 108, y1 = with_options ? 372 : 368;
    g_dim(0, 0, 720, 480, 60);
    if (!band_hit(y0, y1)) return;
    g_fill(x0, y0, x1 - x0, y1 - y0, C9_BG); frame9(x0, y0, x1 - x0, y1 - y0, 0, 2, C9_FRAME);
    draw_lines(text, 360, y0 + 62, x1 - x0 - 40, 42, C9_TEXT, 1, 256);
    if (with_options) { static const char *const yn[2] = { "Yes", "No" };
        for (int i = 0; i < 2; i++) { int y = 260 + i * 48; if (i == ov_sel) g_fill(x0 + 60, y, x1 - x0 - 120, 46, C9_YEL);
            const char *t = yn[i]; int w = txt(&F_S9L, 0, 0, t, 0, 256, 256, 0); txt(&F_S9L, 360 - w / 2, y + 33, t, i == ov_sel ? C9_INK : C9_TEXT, 256, 256, 1); } }
}
static void draw_screen(void)
{
    sscreen *s = &ss[ssp]; const tab_t *T9 = &tabs[cur_tab]; int n = screen_rows(s);
    g_clear(C9_BG);
    if (s->sel < s->scroll) s->scroll = s->sel; if (s->sel >= s->scroll + SS_ROWS) s->scroll = s->sel - SS_ROWS + 1;
    if (band_hit(0, 60)) { txt_fit(&F_S9L, 22, 50, s->title ? s->title : "", T9->col->title, 256, 256, 560);
        if (n > SS_ROWS) { char b[12]; int k = fmt_int(b, s->scroll / SS_ROWS + 1); b[k++] = '/'; fmt_int(b + k, (n + SS_ROWS - 1) / SS_ROWS); small_r(706, 46, b, C9_ICON); } }
    for (int i = 0; i < SS_ROWS; i++) {
        int k = s->scroll + i, y = SS_TOP + i * SS_PITCH; if (k >= n) break; if (!band_hit(y, y + SS_PITCH)) continue;
        char l[64], v[40]; int vk = -1, gr = 0, sub = 0; l[0] = v[0] = 0;
        if (s->kind == SS_PAGE) { const item *it = screen_item(s, k); s_cpy(l, it->label, 64); char t[24]; s_cpy(v, nova_value(it, t), 40); vk = v[0] ? 0 : -1; gr = (it->flags & FL_RESEARCH) != 0; sub = it->type == IT_SUB; }
        else if (s->kind == SS_DELCHOICE) s_cpy(l, k ? "Delete All" : "Delete Item", 64);
        else my_label(k, l, 64);
        int sel = k == s->sel, grab = s->kind == SS_SORT && s->grab == k;
        if (k & 1) {} else g_fill(10, y, 698, SS_PITCH - 1, C9_SHADE);
        if (sel && !grab) g_fill(10, y, 698, SS_PITCH - 1, C9_YEL);
        if (grab) { g_fill(10, y, 698, SS_PITCH - 1, RGB(40,32,8)); frame9(10, y, 698, SS_PITCH - 1, 0, 3, C9_YEL); }
        u32 c = gr ? (sel ? C9_GREYSEL : C9_GREY) : (sel && !grab) ? C9_INK : C9_TEXT;
        if (s->kind == SS_SORT || s->kind == SS_DEL) { char d[4]; fmt_int(d, k + 1); small_r(52, y + 36, d, sel && !grab ? C9_INK : C9_ICON); }
        txt_fit(&F_S9L, s->kind == SS_SORT || s->kind == SS_DEL ? 64 : 40, y + 39, l, c, 256, 256, vk >= 0 ? 380 : 600);
        if (vk >= 0) { int w = txt(&F_S9L, 0, 0, v, 0, SX_COND, 256, 0); txt_fit(&F_S9L, 628 - (w < 240 ? w : 240), y + 39, v, c, SX_COND, 256, 240); }
        else if (sub) txt(&F_S9L, 640, y + 39, "\xe2\x80\xba", c, 256, 256, 1);
        if (grab) { g_tri(670, y + 16, 7, 3, C9_YEL); g_tri(670, y + 40, 7, 1, C9_YEL); }
    }
    scrollbar(712, SS_TOP, SS_ROWS * SS_PITCH - 4, s->scroll, SS_ROWS, n);
    softkey(10, 420, 62, 54, 0, 0);
    if (s->kind == SS_SORT && band_hit(420, 476)) softkey(84, 426, 250, 46, "MENU/SET", s->grab >= 0 ? L2("Drop here") : L2("Select item"));
}
static void draw_toast(void)
{
    if (!toast_msg) return;
    int w = txt(&F_S9L, 0, 0, toast_msg, 0, 230, 230, 0) + 48, x0 = 360 - w / 2 + 40, y0 = 380;
    if (!band_hit(y0, y0 + 50)) return;
    g_rrect(x0, y0, w, 50, 8, RGBA(30,30,30,240)); frame9(x0, y0, w, 50, 8, 2, C9_ICON);
    txt(&F_S9L, x0 + 24, y0 + 34, toast_msg, C9_TEXT, 230, 230, 1);
}
void s9_draw(void)
{
    g_noclip();
    if (!s_open || native_item >= 0) { g_clear(0); return; }
    s9_hits();                                                     /* touch pass: records only during the first band */
    if (ov == OV_SCREEN || ((ov == OV_POPUP || ov == OV_NUM || ov == OV_CONFIRM || ov == OV_MSG || ov == OV_HELP) && ssp >= 0)) {
        draw_screen();
        if (ov == OV_POPUP || ov == OV_NUM) draw_popup(); else if (ov == OV_CONFIRM) draw_box(cf_text, 1); else if (ov == OV_MSG) draw_box(msg_text, 0); else if (ov == OV_HELP) draw_help();
        draw_toast(); return;
    }
    g_clear(C9_BG);
    draw_tabs(); draw_subs(); draw_header(); draw_list(); draw_guide();
    switch (ov) {
    case OV_POPUP: case OV_NUM: draw_popup(); draw_guide(); break;
    case OV_HELP: draw_help(); break;
    case OV_MSG: draw_box(msg_text, 0); break;
    case OV_CONFIRM: draw_box(cf_text, 1); break;
    }
    draw_toast();
}
/* ------------------------------------------------------------------ config */
char *s9_cfg_save(char *p)
{
    p = s_cat_raw(p, "s9.on="); p += fmt_int(p, s9_enabled); *p++ = '\n'; *p = 0;
    p = s_cat_raw(p, "s9.guide="); p += fmt_int(p, s9_guide); *p++ = '\n'; *p = 0;
    p = s_cat_raw(p, "s9.bar="); p += fmt_int(p, s9_bar); *p++ = '\n'; *p = 0;
    p = s_cat_raw(p, "s9.myflags="); p += fmt_int(p, my.flags); *p++ = '\n'; *p = 0;
    p = s_cat_raw(p, "s9.my=");
    for (int k = 0; k < my.count; k++) { if (k) *p++ = ','; p += fmt_int(p, my.key[k]); }
    *p++ = '\n'; *p = 0; return p;
}
static int keyis(const char *k, int n, const char *w) { int i = 0; for (; i < n; i++) if (k[i] != w[i]) return 0; return w[n] == 0; }
static int num(const char **s) { int v = 0, neg = 0; if (**s == '-') { neg = 1; (*s)++; } while (**s >= '0' && **s <= '9') { v = v < 100000000 ? v * 10 + (**s - '0') : 1000000000; (*s)++; } return neg ? -v : v; }
int s9_cfg_line(const char *key, int n, const char *v)
{
    if (n < 3 || key[0] != 's' || key[1] != '9' || key[2] != '.') return 0;
    if (keyis(key, n, "s9.on")) s9_enabled = num(&v) ? 1 : 0;
    else if (keyis(key, n, "s9.guide")) s9_guide = num(&v) ? 1 : 0;
    else if (keyis(key, n, "s9.bar")) s9_bar = num(&v) ? 1 : 0;
    else if (keyis(key, n, "s9.myflags")) my.flags = (u8)(num(&v) & 1);
    else if (keyis(key, n, "s9.my")) { my.count = 0; while (*v >= '0' && *v <= '9' && my.count < NM_MY_MAX) { int k = num(&v); if (k > 0 && k < 0x10000) nm_my_add(&my, (u16)k); if (*v == ',') v++; else break; } if (ntabs) build_mymenu(); }
    opt_seen = opt_sig();                                       /* build 3: the loaded state is what the file holds */
    return 1;
}
/* ------------------------------------------------------------------ test hooks */
void s9_goto(int t, int sub, int row, int f)
{
    if (!ntabs) s9_init();
    cur_tab = clampi(t, 0, ntabs - 1); cur_sub[cur_tab] = clampi(sub, 0, tabs[cur_tab].count - 1); cache_sub = -1; need_cache();
    cur_row[sub_index()] = clampi(row, 0, nvis ? nvis - 1 : 0); focus = f; ov = OV_NONE; ssp = -1; enter_sub(); fade_t0 = now - 1000;
}
/* build 3 test hooks (emu.py): go to the row with this label (any tab; the first match, tab order), focus on the list.
 * Returns tab | sub << 8 | row << 16, or -1. The current row's label / value text into b. */
int s9_test_find(const char *label)
{
    if (!ntabs) s9_init();
    char b[64];
    for (int t = 0; t < ntabs; t++) for (int k = 0; k < tabs[t].count; k++) {
        const sub_t *sb = &subs[tabs[t].first + k];
        for (int i = 0; i < sb->count; i++) { row_label(row_of(sb, i), b, 64); if (!s_eq(b, label)) continue;
            cur_tab = t; cur_sub[t] = k; cache_sub = -1; need_cache();
            for (int v = 0; v < nvis; v++) if (vis[v] == i) { cur_row[sub_index()] = v; focus = F_LIST; ov = OV_NONE; ssp = -1; show_row(1); return t | k << 8 | v << 16; }
        } }
    return -1;
}
int s9_test_find_nat(int item)
{
    if (!ntabs) s9_init();
    for (int t = 0; t < ntabs; t++) for (int k = 0; k < tabs[t].count; k++) {
        const sub_t *sb = &subs[tabs[t].first + k];
        for (int i = 0; i < sb->count; i++) { const row_t *r = row_of(sb, i); if (r->kind != RK_NAT || r->ref != item) continue;
            cur_tab = t; cur_sub[t] = k; cache_sub = -1; need_cache();
            for (int v = 0; v < nvis; v++) if (vis[v] == i) { cur_row[sub_index()] = v; focus = F_LIST; ov = OV_NONE; ssp = -1; show_row(1); return t | k << 8 | v << 16; }
        } }
    return -1;
}
int s9_test_force_state(int item, int st) { u32 a = nm_items[item].entry[0] + 2; int o = p_peek8(a); if (st >= 0) p_poke8(a, (u8)st); cache_sub = -1; return o; }
int s9_test_label(char *b) { const row_t *r = cur_rowp(); b[0] = 0; if (!r) return -1; row_label(r, b, 64); return r->kind | (r->kind == RK_NAT ? r->ref : 0) << 8; }
int s9_test_value(char *b) { const row_t *r = cur_rowp(); b[0] = 0; if (!r) return -2; int gr, ch; int k = row_value(r, b, 40, &gr, &ch); return k | gr << 4; }
int s9_test_misc(int what) { return what == 0 ? native_item : what == 1 ? my.count : what == 2 ? (int)ov : what == 3 ? ssp : what == 4 ? (int)c9_yel : what == 5 ? deleg : what == 6 ? my_dirty : what == 7 ? (my.count ? my.key[0] : -1) : what == 8 ? (ov == OV_POPUP && ov_sel < ov_n ? pop_vals[ov_sel] : -1) : what == 9 ? s_open : what == 10 ? focus : -1; }
int s9_state(void) { return focus | ov << 4 | cur_tab << 8 | cur_sub[cur_tab] << 12 | sel_row() << 20; }
void s9_mymenu_add_key(u16 key) { nm_my_add(&my, key); if (ntabs) build_mymenu(); }
