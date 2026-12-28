/* NOVA menu content. Items marked FL_RESEARCH are placeholders for features whose firmware side is still being mapped. */
#include "s9menu.h"                                 /* S9: */
#include "menu.h"
#include "feat.h"
#include "lutgroups.h"
#include "g9menu.h"
#include "snap.h"   /* G9P */
#include "i18n.h"
#define N(a) (int)(sizeof(a) / sizeof(a[0]))
#ifndef NOVA_VERSION
#define NOVA_VERSION "slim 1"
#endif
static void look_changed(const item *it) { (void)it; feat_apply_look(); }
static void limit_changed(const item *it) { (void)it; feat_apply_rec_limit(); menu_toast(feat_status(), 1800); }
#ifdef NOVA_TEST
static void act_shot(const item *it) { (void)it; feat_screenshot(); }   /* slim: developer tool, TEST build only */
#endif
void pages_lang_names(void);
static void theme_changed(const item *it);
static void act_reset(const item *it) { (void)it; feat_reset_all(); theme_changed(0); menu_toast(tr("NOVA settings reset"), 1600); }
static const char *inf_cfg(const item *it) { (void)it; return feat_cfg_state(); }
/* word-wrapped small text */
static int wrap(const char *s, int x, int y, int w, u32 c)
{
    char line[64]; int n = 0, lines = 0; s = tr(s);
    while (*s) {
        const char *e = s; while (*e && *e != ' ') e++;
        int wl = (int)(e - s); char t[64]; int k = 0; for (int i = 0; i < n; i++) t[k++] = line[i]; if (n && k < 62) t[k++] = ' '; for (int i = 0; i < wl && k < 62; i++) t[k++] = s[i]; t[k] = 0;
        if (n && g_text_w(&F_SMALL, t) > w) { line[n] = 0; g_text(&F_SMALL, x, y + lines * 19, line, c); lines++; n = 0; continue; }
        for (int i = 0; i < k; i++) line[i] = t[i]; n = k; s = *e ? e + 1 : e;
    }
    if (n) { line[n] = 0; g_text(&F_SMALL, x, y + lines * 19, line, c); lines++; }
    return lines;
}
static int preview_look = -1;            /* look shown in the side panel; -1 = the active one */
static void curve_panel(const page *p, int sel, int x, int y, int w, int h)
{
    (void)p; (void)sel; (void)h; int lk = preview_look >= 0 ? preview_look : cfg.look;
    int gx = x + 16, gy = y + 46, gw = w - 32, gh = 150;
    const char *nm = lk ? look_get(lk)->name : (tone_active() ? "Custom tone" : "Camera default");
    g_text(&F_BOLD, x + 16, y + 12, nm, T.text);
    g_rrect(gx, gy, gw, gh, 8, RGB(20,20,24));
    for (int i = 1; i < 4; i++) { g_fill(gx + gw * i / 4, gy + 4, 1, gh - 8, T.line); g_fill(gx + 4, gy + gh * i / 4, gw - 8, 1, T.line); }
    /* x axis in stops: 10 stops below sensor clip across the width; y linear output */
    static int ys[240], yl[240]; int W = gw - 8, H = gh - 10;
    static u32 ckey; u32 key = 0x811c9dc5u ^ (u32)lk ^ ((u32)gx << 10) ^ ((u32)gy << 20);       /* the curve is recomputed only when something it depends on changed, not for every band of every frame */
    { const u8 *q = (const u8 *)&cfg; for (unsigned i = 0; i < sizeof cfg; i++) key = (key ^ q[i]) * 0x01000193u; key ^= (u32)tone_active() << 1; key |= 1; }
    if (key != ckey) { ckey = key;
    static const u16 P2[17] = {65535,62757,60097,57550,55109,52773,50535,48393,46341,44376,42495,40693,38968,37316,35734,34219,32768};   /* 2^(-k/16) * 65536 */
    for (int i = 0; i < W; i++) {
        u32 st = (u32)(10 * 256) * (u32)(W - 1 - i) / (u32)(W - 1), si = st >> 8, fr = st & 255, k = fr >> 4, f = fr & 15;
        u32 m = (P2[k] * (16 - f) + P2[k + 1] * f) >> 4;                 /* 2^(-frac) in 0.16 */
        u32 xin = (u32)(((unsigned long long)(16384u >> si) * m) >> 16);
        ys[i] = (gy + gh - 5) * 16 - look_curve_y(-1, (int)xin) * H / 1024; yl[i] = (gy + gh - 5) * 16 - look_curve_y(lk, (int)xin) * H / 1024;
    } }
    for (int pass = 0; pass < 2; pass++) { const int *v = pass ? yl : ys; u32 col = pass ? T.accent : T.dim; int th = pass ? 22 : 12;   /* half thickness in 1/16 px */
        for (int i = 0; i < W; i++) { int a = v[i > 0 ? i - 1 : 0], b2 = v[i], lo = a < b2 ? a : b2, hi = a < b2 ? b2 : a;
            for (int py = (lo - th) / 16 - 1; py <= (hi + th) / 16 + 1; py++) { int c16 = py * 16 + 8, d = c16 < lo ? lo - c16 : (c16 > hi ? c16 - hi : 0), cov = (th + 8 - d) * 255 / 16;
                if (cov <= 0) continue; if (cov > 255) cov = 255; g_plot(gx + 4 + i, py, (col & 0xffffff) | ((u32)cov << 24)); } } }
    g_text(&F_SMALL, gx, gy + gh + 4, "shadows", T.dim); g_text_r(&F_SMALL, gx + gw, gy + gh + 4, "highlights", T.dim);
    int yy = gy + gh + 30;
    if (lk) {
        const look *L = look_get(lk); char b[40]; b[0] = 0;
        yy += 19 * wrap(L->desc, x + 16, yy, w - 32, T.dim) + 8;
        g_text(&F_SMALL, x + 16, yy, L->group < N_LOOK_GROUPS ? look_groups[L->group] : "My looks", T.text);
        b[0] = 0; s_cat(b, "Mix "); fmt_int(b + 4, cfg.look_strength); s_cat(b, "%"); g_text_r(&F_SMALL, x + w - 16, yy, b, T.text);
    } else wrap("The camera's own curve for the selected Photo Style.", x + 16, yy, w - 32, T.dim);
}
/* ---- browsers: looks and Live LUTs grouped by category; item.min carries the index ---- */
static item look_items[140 + MAX_USER_LOOKS]; static page look_pages[N_LOOK_GROUPS + 1]; static item look_index[N_LOOK_GROUPS + 2]; static page pg_look_browser;
static item lut_items[MAXLUT + 1]; static page lut_pages[N_LUT_GROUPS]; static item lut_index[N_LUT_GROUPS + 1]; static int n_lut_index;
static const char *inf_look_on(const item *it) { return cfg.look == it->min ? "Active" : ""; }
static const char *inf_lut_on(const item *it) { return cfg.lut == it->min ? "Active" : ""; }
static void pick_look(const item *it) { cfg.look = cfg.look == it->min ? 0 : it->min; feat_apply_look(); menu_toast(cfg.look ? look_get(cfg.look)->name : "Look off", 1200); }
static void pick_lut(const item *it) { feat_lut_select(cfg.lut == it->min ? 0 : it->min); menu_toast(cfg.lut ? lut_name[cfg.lut - 1] : (it->min ? "Could not load LUT" : "LUT off"), 1200); }
static void look_side(const page *p, int sel, int x, int y, int w, int h) { preview_look = p->items[sel].min; curve_panel(p, sel, x, y, w, h); preview_look = -1; }
static const char *inf_cur_look(const item *it) { (void)it; return cfg.look ? look_get(cfg.look)->name : "Off"; }
static const char *inf_cur_lut(const item *it) { (void)it; return (cfg.lut > 0 && cfg.lut <= n_luts) ? lut_name[cfg.lut - 1] : (n_luts ? "Off" : "No NOVALUTS.BIN"); }
static page pg_lut_browser = {"Live LUT library", IC_LAYERS, lut_index, 1, 0};
static void look_off(const item *it) { (void)it; cfg.look = 0; feat_apply_look(); menu_toast("Look off", 1000); }
static void lut_off(const item *it) { (void)it; feat_lut_select(0); menu_toast("LUT off", 1000); }
static const char *inf_count(const item *it) { static char b[12]; fmt_int(b, it->max); return b; }
static void browsers_init(void)
{
    int n = 0;
    look_index[0] = (item){"No look", IT_ACTION, 0, IC_RADIO_BUTTON_UNCHECKED, 0,0,0, 0,0,0,0, look_off, 0, "Camera curves and colour", 0};
    for (int g = 0; g < N_LOOK_GROUPS; g++) {
        int first = n;
        for (int i = 0; i < n_looks && n < 140; i++) if (looks[i].group == g)
            look_items[n++] = (item){looks[i].name, IT_ACTION, 0, looks[i].mono ? IC_FILTER_B_AND_W : IC_FILTER_VINTAGE, 0,0,0, i + 1,0,0,0, pick_look, 0, looks[i].desc, inf_look_on};
        look_pages[g] = (page){look_groups[g], IC_FILTER_VINTAGE, look_items + first, n - first, look_side};
        look_index[g + 1] = (item){look_groups[g], IT_SUB, 0, IC_FOLDER, 0,0,0, 0, n - first,0,0, 0, &look_pages[g], "Tone curve and colour response, set SET to switch on or off", inf_count};
    }
    { int first = n, k = N_LOOK_GROUPS + 1;
      for (int i = 0; i < n_user_looks; i++) { const look *L = look_get(n_looks + 1 + i); look_items[n++] = (item){L->name, IT_ACTION, 0, IC_STAR, 0,0,0, n_looks + 1 + i,0,0,0, pick_look, 0, L->desc, inf_look_on}; }
      if (n > first) { look_pages[N_LOOK_GROUPS] = (page){"My looks", IC_STAR, look_items + first, n - first, look_side}; look_index[k++] = (item){"My looks", IT_SUB, 0, IC_STAR, 0,0,0, 0, n - first,0,0, 0, &look_pages[N_LOOK_GROUPS], "LOOKnn.GXL files from the card (tools/mklook.py)", inf_count}; }
      pg_look_browser = (page){"Look library", IC_FILTER_VINTAGE, look_index, k, curve_panel}; }
    n = 0; n_lut_index = 0;
    lut_index[n_lut_index++] = (item){"No LUT", IT_ACTION, 0, IC_RADIO_BUTTON_UNCHECKED, 0,0,0, 0,0,0,0, lut_off, 0, "Switch the 3D LUT stage off", 0};
    for (int gi = 0; gi < N_LUT_GROUPS; gi++) {
        int g = gi == 0 ? LUT_GROUP_CARD : gi <= LUT_GROUP_CARD ? gi - 1 : gi;   /* b21 (D.24): card LUTs first, as "Custom" */
        int first = n;
        for (int i = 0; i < n_luts; i++) if (lut_group[i] == g) lut_items[n++] = (item){lut_name[i], IT_ACTION, 0, g == 1 ? IC_GRADIENT : IC_LAYERS, 0,0,0, i + 1,0,0,0, pick_lut, 0, "SET loads it into the camera's 9x9x9 colour table", inf_lut_on};
        if (n == first) continue;
        const char *gname = g == LUT_GROUP_CARD ? "Custom" : LUT_GROUP[g];     /* shown only when the card has LUTs (empty groups are skipped) */
        lut_pages[g] = (page){gname, IC_LAYERS, lut_items + first, n - first, 0};
        lut_index[n_lut_index++] = (item){gname, IT_SUB, 0, IC_FOLDER, 0,0,0, 0, n - first,0,0, 0, &lut_pages[g], "Applied live to the viewfinder, photos and video", inf_count};
    }
    pg_lut_browser.n = n_lut_index;
}
static const item it_tone[] = {
 {"Contrast", IT_INT, 0, IC_CONTRAST, &cfg.t_contrast, 0,0, -50,50,5,0, look_changed, 0, "S-curve around middle grey", 0},
 {"Shadows", IT_INT, 0, IC_BRIGHTNESS_6, &cfg.t_shadows, 0,0, -50,50,5,0, look_changed, 0, "Open or deepen the dark tones", 0},
 {"Highlights", IT_INT, 0, IC_WB_SUNNY, &cfg.t_highlights, 0,0, -50,50,5,0, look_changed, 0, "Brighten or hold back the bright tones", 0},
 {"Midtones", IT_INT, 0, IC_EXPOSURE, &cfg.t_mid, 0,0, -50,50,5,0, look_changed, 0, "Overall brightness without moving black or white", 0},
 {"Black level", IT_INT, 0, IC_GRADIENT, &cfg.t_black, 0,0, 0,30,1,"%", look_changed, 0, "Raise the darkest output (matte look, video pedestal)", 0},
 {"White level", IT_INT, 0, IC_GRADIENT, &cfg.t_white, 0,0, 0,30,1,"%", look_changed, 0, "Lower the brightest output", 0},
};
static const page pg_tone = {"Tone tuner", IC_SHOW_CHART, it_tone, N(it_tone), curve_panel};
static const u32 BANDCOL[8] = { RGB(232,52,52), RGB(240,140,60), RGB(240,212,60), RGB(80,190,80), RGB(60,200,200), RGB(70,110,235), RGB(150,90,230), RGB(225,70,190) };
static const page pg_mixh, pg_mixs, pg_mixl, pg_post;
static int hsl_count_mode(int mode)
{
    const int *v = mode == 0 ? &cfg.cm_h0 : mode == 1 ? &cfg.cm_s0 : cm_l;
    int n = 0; for (int i = 0; i < 8; i++) if (v[i]) n++;
    return n;
}
static const char *inf_hsl_cnt(int mode)
{
    static char b[3][8]; int n = hsl_count_mode(mode);
    if (!n) return "";
    b[mode][0] = (char)('0' + n); b[mode][1] = '/'; b[mode][2] = '8'; b[mode][3] = 0;
    return b[mode];
}
static const char *inf_mixh(const item *it) { (void)it; return inf_hsl_cnt(0); }
static const char *inf_mixs(const item *it) { (void)it; return inf_hsl_cnt(1); }
static const char *inf_mixl(const item *it) { (void)it; return inf_hsl_cnt(2); }
int pages_is_hsl(const page *p) { return p == &pg_mixh ? 0 : p == &pg_mixs ? 1 : p == &pg_mixl ? 2 : -1; }
const page *pages_hsl_page(int mode) { return mode == 0 ? &pg_mixh : mode == 1 ? &pg_mixs : mode == 2 ? &pg_mixl : 0; }
static void mixer_panel(const page *p, int sel, int x, int y, int w, int h)
{
    (void)h;
    int mode = 1, hi_band = -1;
    if (p == &pg_mixh) { mode = 0; hi_band = sel; }
    else if (p == &pg_mixs) { mode = 1; hi_band = sel; }
    else if (p == &pg_mixl) { mode = 2; hi_band = sel; }
    else if (p == &pg_post) { mode = (sel >= 1 && sel <= 3) ? (sel - 1) : (hsl_count_mode(0) ? 0 : hsl_count_mode(2) ? 2 : 1); }
    const int *vals = mode == 0 ? &cfg.cm_h0 : mode == 1 ? &cfg.cm_s0 : cm_l;
    int vmax = mode == 0 ? 24 : mode == 1 ? 100 : 50;
    const char *ttl = mode == 0 ? "Hue per colour" : mode == 1 ? "Saturation per colour" : "Luminance per colour";
    g_textb_fit(&F_MDB, x + 16, y + 32, ttl, T.text, 0, w - 32);
    int bx = x + 42, bar_w = w - 102; if (bar_w < 40) bar_w = 40;
    int mid = bx + bar_w / 2;
    for (int i = 0; i < 8; i++) {
        int yy = y + 46 + i * 25, v = vals[i];
        int bw = bar_w * (vmax + v) / (2 * vmax);
        if (bw < 2) bw = 2; if (bw > bar_w) bw = bar_w;
        g_rrect(x + 16, yy + 3, 16, 16, 8, BANDCOL[i]);
        g_rrect(bx, yy + 7, bar_w, 8, 4, RGB(20,20,24));
        g_rrect(bx, yy + 7, bw, 8, 4, hi_band == i ? T.accent : BANDCOL[i]);
        g_fill(mid, yy + 4, 1, 14, T.dim);
        if (v) {
            char b[12], *q = b;
            if (v > 0) *q++ = '+';
            q += fmt_int(q, v);
            if (mode != 0) *q++ = '%';
            *q = 0;
            g_textb_r(&F_SM, x + w - 10, yy + 16, b, hi_band == i ? T.accent : T.text, 0);
        }
    }
    /* H / S / L mode strip (also tappable inside HSL subpages via menu.c T_HSLTAB) */
    static const char *const MLAB[3] = { "H", "S", "L" };
    int pw = (w - 32 - 8) / 3, py = y + 254;
    for (int m = 0; m < 3; m++) {
        int px = x + 16 + m * (pw + 4), act = (m == mode), cnt = hsl_count_mode(m);
        g_rrect(px, py, pw, 28, 14, act ? T.accent : RGB(32, 32, 38));
        char tb[8]; tb[0] = MLAB[m][0];
        if (cnt) { tb[1] = ' '; tb[2] = (char)('0' + cnt); tb[3] = 0; } else tb[1] = 0;
        g_textb_c(&F_SM, px + pw / 2, py + 20, tb, act ? T.accent_text : (cnt ? T.text : T.dim), 0);
    }
    if (hi_band >= 0) {
        g_textb(&F_SM, x + 16, py + 52, "PLAY: H/S/L  AF: 0", T.dim, 0);
    }
}
#define MIX(i, f, lbl, help) {lbl, IT_INT, FL_EXP, IC_PALETTE, &cfg.f, 0,0, -100,100,5,"%", look_changed, 0, help, 0}
#define HUE(i, f, lbl) {lbl, IT_INT, FL_EXP, IC_TUNE, &cfg.f, 0,0, -24,24,1,0, look_changed, 0, "Rotates this colour band (units to be calibrated)", 0}
#define LUM(i, lbl) {lbl, IT_INT, FL_EXP, IC_BRIGHTNESS_6, &cm_l[i], 0,0, -50,50,5,"%", luma_changed, 0, "Brightness of this colour band (via 3D LUT, live in photo & video)", 0}
static void look_changed(const item *it);
static void luma_changed(const item *it) { (void)it; feat_apply_engine(); }
static void act_reset_hsl(const item *it)
{
    (void)it; int *ms = &cfg.cm_s0, *mh = &cfg.cm_h0;
    for (int i = 0; i < 8; i++) { ms[i] = 0; mh[i] = 0; cm_l[i] = 0; }
    feat_apply_look(); menu_toast(tr("HSL reset"), 1200);
}
static const item it_mixh[] = { HUE(0, cm_h0, "Reds"), HUE(1, cm_h1, "Oranges / skin"), HUE(2, cm_h2, "Yellows"), HUE(3, cm_h3, "Greens"), HUE(4, cm_h4, "Cyans"), HUE(5, cm_h5, "Blues"), HUE(6, cm_h6, "Violets"), HUE(7, cm_h7, "Magentas") };
static const page pg_mixh = {"Hue per colour", IC_TUNE, it_mixh, N(it_mixh), mixer_panel};
static const item it_mixs[] = { MIX(0, cm_s0, "Reds", "Saturation of this colour band only"), MIX(1, cm_s1, "Oranges / skin", "Skin tones live here"), MIX(2, cm_s2, "Yellows", 0), MIX(3, cm_s3, "Greens", "Foliage"), MIX(4, cm_s4, "Cyans", 0), MIX(5, cm_s5, "Blues", "Skies"), MIX(6, cm_s6, "Violets", 0), MIX(7, cm_s7, "Magentas", 0) };
static const page pg_mixs = {"Saturation per colour", IC_PALETTE, it_mixs, N(it_mixs), mixer_panel};
static const item it_mixl[] = { LUM(0, "Reds"), LUM(1, "Oranges / skin"), LUM(2, "Yellows"), LUM(3, "Greens"), LUM(4, "Cyans"), LUM(5, "Blues"), LUM(6, "Violets"), LUM(7, "Magentas") };
static const page pg_mixl = {"Luminance per colour", IC_BRIGHTNESS_6, it_mixl, N(it_mixl), mixer_panel};
static void native_changed(const item *it) { (void)it; feat_apply_native(); menu_toast(feat_status(), 2200); }
static void engine_changed(const item *it) { (void)it; feat_apply_look(); }
static void variant_changed(const item *it) { (void)it; int n = feat_film_nvar(cfg.look); if (cfg.film_var > n) cfg.film_var = n; feat_apply_look(); menu_toast(feat_status(), 1400); }
static const char *inf_variant(const item *it)
{
    (void)it; static char b[40];
    if (!feat_film_is_lut(cfg.look)) return "No film variants";
    if (!feat_film_nvar(cfg.look)) return "Only one scan";
    b[0] = 0; s_cat(b, cfg.film_var ? feat_film_var_name(cfg.look, cfg.film_var) : "Canonical"); return b;
}
static void grain_changed(const item *it) { (void)it; feat_grain_changed(); menu_toast(feat_status(), 1400); }
extern volatile u32 nova_rtc_ymd;
static void stillfx_changed(const item *it) { (void)it; feat_stillfx_changed(); }
static void act_reset_stillfx(const item *it)
{
    (void)it;
    still_border = 0; still_date = 0; still_glow = 0;
    feat_stillfx_changed();
    menu_toast(tr("Still FX reset"), 1200);
}
static const char *const BORDERS[] = {"Off", "White frame", "Black frame", "2.39:1 Cine", "XPan 65:24", "35mm Film", "Follow guide"};
static const char *const DATES[] = {"Off", "'YY MM DD", "YYYY.MM.DD", "MM DD 'YY"};
static const char *const DSTYLES[] = {"Amber glow", "Warm white", "Red glow"};
static const char *const GLOWS[] = {"Off", "Black Mist", "Halation", "Mist + Halation"};
static const char *const GLOWSTR[] = {"Low", "Standard", "High"};
static void fmt_rtc_date(char *dst, int fmt)
{
    u32 ymd = nova_rtc_ymd;
    int yr = (ymd >= 20000101u && ymd <= 20991231u) ? (int)(ymd / 10000u) : 2026;
    int mo = (ymd >= 20000101u && ymd <= 20991231u) ? (int)((ymd / 100u) % 100u) : 12;
    int dy = (ymd >= 20000101u && ymd <= 20991231u) ? (int)(ymd % 100u) : 16;
    int y2 = yr % 100;
    if (fmt == 1) {
        dst[0]='\''; dst[1]=(char)('0'+y2/10); dst[2]=(char)('0'+y2%10); dst[3]=' ';
        dst[4]=(char)('0'+mo/10); dst[5]=(char)('0'+mo%10); dst[6]=' ';
        dst[7]=(char)('0'+dy/10); dst[8]=(char)('0'+dy%10); dst[9]=0;
    } else if (fmt == 2) {
        dst[0]=(char)('0'+yr/1000); dst[1]=(char)('0'+(yr/100)%10); dst[2]=(char)('0'+(yr/10)%10); dst[3]=(char)('0'+yr%10); dst[4]='.';
        dst[5]=(char)('0'+mo/10); dst[6]=(char)('0'+mo%10); dst[7]='.';
        dst[8]=(char)('0'+dy/10); dst[9]=(char)('0'+dy%10); dst[10]=0;
    } else {
        dst[0]=(char)('0'+mo/10); dst[1]=(char)('0'+mo%10); dst[2]=' ';
        dst[3]=(char)('0'+dy/10); dst[4]=(char)('0'+dy%10); dst[5]=' ';
        dst[6]='\''; dst[7]=(char)('0'+y2/10); dst[8]=(char)('0'+y2%10); dst[9]=0;
    }
}
static void stillfx_panel(const page *p, int sel, int x, int y, int w, int h)
{
    (void)p; (void)sel; (void)h;
    g_text(&F_BOLD, x + 16, y + 12, "Still post-process", T.text);
    int fw = w - 32, fh = fw * 3 / 4;
    if (fh > 152) { fh = 152; fw = fh * 4 / 3; }
    int fx = x + (w - fw) / 2, fy = y + 48;
    /* Simulated photo scene (dark night sky + horizon + bright lamp) */
    g_rrect(fx, fy, fw, fh, 6, RGB(28, 34, 46));
    g_fill(fx + 2, fy + fh * 62 / 100, fw - 4, fh - fh * 62 / 100 - 2, RGB(20, 22, 26));
    /* Glow preview around simulated light source */
    int lx = fx + fw * 32 / 100, ly = fy + fh * 38 / 100;
    if (still_glow) {
        int r = 10 + still_glow_str * 5;
        u32 gc = still_glow == 1 ? RGB(170, 175, 185) : still_glow == 2 ? RGB(215, 72, 48) : RGB(225, 128, 86);
        g_rrect(lx - r, ly - r, r * 2, r * 2, r, gc);
    }
    g_rrect(lx - 4, ly - 4, 8, 8, 4, RGB(255, 252, 240));
    /* Border preview */
    int in_r = 0, in_b = 0;
    if (still_border == 1 || still_border == 2) {
        int bw = 8; u32 bc = still_border == 1 ? RGB(244, 244, 244) : RGB(10, 10, 12);
        g_fill(fx, fy, fw, bw, bc); g_fill(fx, fy + fh - bw, fw, bw, bc);
        g_fill(fx, fy, bw, fh, bc); g_fill(fx + fw - bw, fy, bw, fh, bc);
        in_r = bw; in_b = bw;
    } else if (still_border == 3 || still_border == 4 || still_border == 6) {
        int bar = still_border == 4 ? (fh * 26 / 100) : (fh * 20 / 100);
        g_fill(fx, fy, fw, bar, RGB(8, 8, 10)); g_fill(fx, fy + fh - bar, fw, bar, RGB(8, 8, 10));
        in_b = bar;
    } else if (still_border == 5) {
        int bh = fh * 13 / 100; if (bh < 12) bh = 12;
        g_fill(fx, fy, fw, bh, RGB(14, 14, 16)); g_fill(fx, fy + fh - bh, fw, bh, RGB(14, 14, 16));
        for (int i = 0; i < 8; i++) {
            int sx = fx + 6 + i * (fw - 12) / 8;
            g_rrect(sx, fy + 3, 10, bh - 6, 2, RGB(236, 236, 236));
            g_rrect(sx, fy + fh - bh + 3, 10, bh - 6, 2, RGB(236, 236, 236));
        }
        in_b = bh;
    }
    /* Quartz date preview (live RTC) */
    if (still_date) {
        u32 dc = still_date_style == 0 ? RGB(255, 148, 48) : still_date_style == 1 ? RGB(248, 244, 232) : RGB(242, 68, 52);
        char ds[16]; fmt_rtc_date(ds, still_date);
        g_text_r(&F_SMALL, fx + fw - in_r - 6, fy + fh - in_b - 6, ds, dc);
    }
    int ty = fy + fh + 24;
    g_text(&F_SMALL, x + 14, ty, "Film border", T.dim);
    g_text_r(&F_SMALL, x + w - 12, ty, still_border ? BORDERS[still_border] : "Off", still_border ? T.text : T.dim);
    g_text(&F_SMALL, x + 14, ty + 24, "Date stamp", T.dim);
    g_text_r(&F_SMALL, x + w - 12, ty + 24, still_date ? DATES[still_date] : "Off", still_date ? T.text : T.dim);
    g_text(&F_SMALL, x + 14, ty + 48, "Halation / Bloom", T.dim);
    g_text_r(&F_SMALL, x + w - 12, ty + 48, still_glow ? GLOWS[still_glow] : "Off", still_glow ? T.accent : T.dim);
}
static const item it_post[] = {
 {"Colour mixer", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0},
 {"Hue per colour", IT_SUB, FL_EXP, IC_TUNE, 0, 0,0, 0,0,0,0, 0, &pg_mixh, "Shift each band towards its neighbours", inf_mixh},
 {"Saturation per colour", IT_SUB, FL_EXP, IC_PALETTE, 0, 0,0, 0,0,0,0, 0, &pg_mixs, "Adjust saturation of each colour band", inf_mixs},
 {"Luminance per colour", IT_SUB, FL_EXP, IC_BRIGHTNESS_6, 0, 0,0, 0,0,0,0, 0, &pg_mixl, "Brighten or darken each colour band (works in photo & video)", inf_mixl},
 {"Reset HSL", IT_ACTION, 0, IC_RESTART_ALT, 0, 0,0, 0,0,0,0, act_reset_hsl, 0, "Zero all hue, saturation and luminance adjustments", 0},
 {"Still post-process", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0},
 {"Film border", IT_CHOICE, FL_NEW, IC_CROP_FREE, &still_border, BORDERS, N(BORDERS), 0,0,0,0, stillfx_changed, 0, "Add a frame, cinema matte or 35mm sprocket border to JPEG stills (RAW untouched)", 0},
 {"Date stamp", IT_CHOICE, FL_NEW, IC_TIMER, &still_date, DATES, N(DATES), 0,0,0,0, stillfx_changed, 0, "Imprint camera RTC date onto JPEG stills (RAW untouched), auto-avoids borders", 0},
 {"Stamp style", IT_CHOICE, FL_NEW, IC_WB_SUNNY, &still_date_style, DSTYLES, N(DSTYLES), 0,0,0,0, stillfx_changed, 0, "Quartz LED date colour and optical glow style", 0},
 {"Halation / Bloom", IT_CHOICE, FL_NEW, IC_BRIGHTNESS_6, &still_glow, GLOWS, N(GLOWS), 0,0,0,0, stillfx_changed, 0, "Optical highlight bloom (Black Mist) or red film halation on JPEG stills (RAW untouched)", 0},
 {"Glow strength", IT_CHOICE, FL_NEW, IC_TUNE, &still_glow_str, GLOWSTR, N(GLOWSTR), 0,0,0,0, stillfx_changed, 0, "Strength of the bloom / halation glow effect", 0},
 {"Reset Still FX", IT_ACTION, 0, IC_RESTART_ALT, 0, 0,0, 0,0,0,0, act_reset_stillfx, 0, "Turn off border, date stamp and glow", 0},
};
static void post_panel(const page *p, int sel, int x, int y, int w, int h)
{
    if (sel <= 4) mixer_panel(p, sel, x, y, w, h);
    else stillfx_panel(p, sel, x, y, w, h);
}
static const page pg_post = {"Colour & FX", IC_PALETTE, it_post, N(it_post), post_panel, "HSL, film borders and date stamp"};
static const char *const GRAINS[] = {"Film default", "Off", "Low", "Standard", "High"};
static const char *const GTYPE[] = {"Lumix", "Rough"};      /* G9G */
static const char *const TEXT4[] = {"Off", "Low", "Standard", "High"};
static const item it_looks[] = {
 {"Photo Styles", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0},   /* b21 (D.26): the camera-menu styles at the top, clearly visible */
 {"Cinelike D / V in Photo Style", IT_TOGGLE, FL_EXP, IC_LOCK_OPEN, &cfg.cinelike, 0,0, 0,0,0,0, native_changed, 0, "The firmware's hidden styles 8 and 9 in the camera's own menu", 0},
 {"L.Monochrome D in Photo Style", IT_TOGGLE, FL_EXP, IC_FILTER_B_AND_W, &cfg.lmonod, 0,0, 0,0,0,0, look_changed, 0, "The camera's L.Monochrome gets Panasonic's L.Monochrome D curve; its name stays L.Monochrome", 0},
 {"Looks", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0},
 {"Look", IT_SUB, FL_EXP, IC_FILTER_VINTAGE, 0, 0,0, 0,0,0,0, 0, &pg_look_browser, "Film stocks (3D LUT films), cinema and camera looks", inf_cur_look},
 {"Live LUT", IT_SUB, FL_EXP, IC_LAYERS, 0, 0,0, 0,0,0,0, 0, &pg_lut_browser, "3D LUT in the camera's own colour stage: film stocks, false colour", inf_cur_lut},
 {"Strength", IT_INT, 0, IC_TUNE, &cfg.look_strength, 0,0, 0,100,10,"%", look_changed, 0, "Film: blends its 3D LUT toward neutral (0) / full film (100). Other looks: camera curve to look", 0},
 {"Film variant", IT_INT, 0, IC_LAYERS, &cfg.film_var, 0,0, 0,4,1,0, variant_changed, 0, "Other scans of the same stock in the film LUT collection", inf_variant},
 {"Film WB", IT_TOGGLE, 0, IC_WB_SUNNY, &film_wb_on, 0,0, 0,0,0,0, engine_changed, 0, "Apply each film's characteristic white balance shift (warmth / tint) before the LUT so Auto WB does not cancel it", 0},
 {"WB warmth", IT_INT, 0, IC_THERMOSTAT, &wb_shift_ab, 0,0, -12,12,1,0, engine_changed, 0, "Amber (+) or blue (-) white balance shift before the film LUT. Peek (DISP.) to tune live", 0},
 {"WB tint", IT_INT, 0, IC_TUNE, &wb_shift_gm, 0,0, -12,12,1,0, engine_changed, 0, "Green (+) or magenta (-) white balance shift before the film LUT", 0},
 {"Tone tuner", IT_SUB, FL_NEW, IC_SHOW_CHART, 0, 0,0, 0,0,0,0, 0, &pg_tone, "Contrast, shadows, highlights and levels on any style", 0},
 {"Grain and texture", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0},
 {"Grain (photos)", IT_CHOICE, FL_EXP, IC_TEXTURE, &cfg.grain, GRAINS, N(GRAINS), 0,0,0,0, grain_changed, 0, "JPEG photos only (RAW untouched), through the camera's Rough Monochrome grain stage; type Lumix replaces its output by NOVA's Lumix grain. Try single shots first: long bursts may drop it; Exif may say Rough Monochrome", 0},
 {"Grain type", IT_CHOICE, FL_EXP, IC_TEXTURE, &cfg.grain_type, GTYPE, N(GTYPE), 0,0,0,0, grain_changed, 0, "Lumix: Panasonic's Grain Effect computed by NOVA (fine, mid-tone grain, luma only), adds ~0.7-1.1 s per JPEG (estimate). Bursts and shots under 1.5 s apart get Rough instead. Not yet tried on the camera", 0},   /* G9G */
 {"Texture (video / live)", IT_CHOICE, FL_EXP, IC_SCIENCE, &cfg.texture, TEXT4, N(TEXT4), 0,0,0,0, engine_changed, 0, "Not film grain: less noise reduction, more detail, so the sensor's own noise shows (stronger at high ISO). Subtle on the LCD: judge it on the file", 0},
 {"Options", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0},
 {"Look colour", IT_TOGGLE, FL_EXP, IC_GRADIENT, &cfg.look_colour, 0,0, 0,0,0,0, look_changed, 0, "Also apply the look's colour response, not only its tone", 0},
 {"Apply instantly", IT_TOGGLE, FL_EXP, IC_BOLT, &cfg.live, 0,0, 0,0,0,0, look_changed, 0, "Write tone and saturation into every frame (image-engine hook)", 0},
};
static const char *const BR4K[] = {"Camera (100)", "125 Mbps", "150 Mbps", "200 Mbps"};
static const char *const GATE[] = {"Off", "4:3 24p"};   /* 4:3 = 4128x3096 (kind 6); 16:9 wide (kind 8) lives under 4K 24p */
static void assist_changed2(const item *it) { (void)it; feat_apply_assist(); }
static void video_changed(const item *it) { (void)it; feat_apply_video(); menu_toast(feat_status(), 2000); }
static const char *const VQN[] = {"Camera menu", "FHD 60p 200M ALL-I", "FHD 30p 200M ALL-I", "FHD 24p 200M ALL-I", "FHD 60p 100M", "FHD 30p 100M", "FHD 24p 100M", "FHD 60p 50M", "FHD 30p 50M"};   /* b28: HD 720 60p removed (AVCHD id) */
static const char *const C24[] = {"Off", "24.00p (crop)", "23.98p full width", "24.00p full width", "16:9 wide"};
static void sscan_changed(const item *it) { (void)it; feat_apply_sscan(); menu_toast(feat_status(), 1800); }
static void sscan_hz_changed(const item *it) { (void)it; if (cfg.sscan) feat_apply_sscan(); }
static const char *inf_sshz(const item *it) { (void)it; static char b[20]; b[0] = 0; char *p = b + fmt_int(b, cfg.sscan_hz / 100); *p++ = '.'; *p++ = (char)('0' + cfg.sscan_hz / 10 % 10); *p++ = (char)('0' + cfg.sscan_hz % 10); *p = 0; s_cat_raw(p, " Hz"); return b; }
extern int og_uv; void og_uv_changed(void);
static void uv_changed(const item *it) { (void)it; og_uv_changed(); }
static const item it_video[] = {
 {"Remove 29:59 limit", IT_TOGGLE, FL_EXP, IC_TIMER, &cfg.rec_limit_off, 0,0, 0,0,0,0, limit_changed, 0, "Patches the limit check in RAM; reverts at power cycle", 0},
 {"Hidden quality", IT_CHOICE, FL_EXP, IC_MOVIE_FILTER, &cfg.vq, VQN, N(VQN), 0,0,0,0, video_changed, 0, "Hidden encoder modes (MP4). Records fine; clips play on a computer, not in the camera. Set back to Camera menu before power-off", 0},
 {"4K bitrate (experimental)", IT_CHOICE, FL_EXP, IC_SPEED, &cfg.br4k, BR4K, N(BR4K), 0,0,0,0, video_changed, 0, "4K modes incl. 4K 24p and open gate: encoder target raised; needs a V60+ card. Experimental: may stop or block recording (then set Camera, or pull the battery). Camera at every start", 0},
 {"Open gate", IT_CHOICE, FL_EXP, IC_ASPECT_RATIO, &cfg.open_gate, GATE, N(GATE), 0,0,0,0, video_changed, 0, "Rec Quality 4K 24p + Aspect Ratio 4:3: 3328x2496 24p from the full sensor height (crop 1.11). Not with 4K Photo", 0},
 {"4K 24p", IT_CHOICE, FL_EXP, IC_MOVIE_FILTER, &cfg.c24, C24, N(C24), 0,0,0,0, video_changed, 0, "Set Rec Quality 4K 24p first. 24.00p crop, 23.98/24.00p full width (16:9), or 16:9 wide (4592x2584, any photo aspect). Not with Open gate / Hidden quality", 0},
 {"Ultraviolet", IT_TOGGLE, FL_EXP, IC_VIGNETTE, &og_uv, 0,0, 0,0,0,0, uv_changed, 0, "Full-sensor open gate only: swaps the sensor's colour phase for a purple dream look", 0},
 {"Synchro Scan", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0},
 {"Synchro Scan", IT_TOGGLE, FL_EXP, IC_SHUTTER_SPEED, &cfg.sscan, 0,0, 0,0,0,0, sscan_changed, 0, "Creative Video mode: shutter 1/frequency to remove banding from screens and lights; the camera keeps showing its Tv", 0},
 {"Frequency", IT_INT, FL_EXP, IC_TUNE, &cfg.sscan_hz, 0,0, 2400,100000,10,0, sscan_hz_changed, 0, "0.1 Hz steps. Peek (DISP.) and turn the dial to tune it while watching the picture", inf_sshz},
 {"Audio", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0},
 {"Auto level control off", IT_TOGGLE, FL_EXP, IC_MIC, &cfg.alc_off, 0,0, 0,0,0,0, assist_changed2, 0, "Fixed microphone gain: no pumping, but watch for clipping", 0},
};
static const char *const GUIDES[] = {"Off", "2.39:1", "2:1", "1.85:1", "16:9", "4:3", "1:1", "4:5", "9:16"};
static const char *const DIM[] = {"Off", "20%", "40%", "60%", "80%", "Black"};
static const char *const SAFE[] = {"Off", "90% (action)", "80% (title)"};
static const item it_over[] = {
 {"Frame guide", IT_CHOICE, FL_NEW, IC_CROP_FREE, &cfg.guides, GUIDES, N(GUIDES), 0,0,0,0, stillfx_changed, 0, "Cinema and social-format frame lines over live view", 0},
 {"Outside the frame", IT_CHOICE, FL_NEW, IC_VIGNETTE, &cfg.guide_dim, DIM, N(DIM), 0,0,0,0, 0, 0, "Darkens the area the frame guide crops away. Tiles that would cover camera info leave a gap there", 0},
 {"Safe area", IT_CHOICE, FL_NEW, IC_CROP_FREE, &cfg.safe, SAFE, N(SAFE), 0,0,0,0, 0, 0, "Broadcast safe-area frame inside the picture (thirds and centre mark: use the camera's Guide Line / Center Marker)", 0},
};
static void ecm_changed(const item *it) { (void)it; feat_apply_ecm(); menu_toast(feat_status(), 1600); }
static const char *const LIVEND[] = {"Off", "ND4 (4)", "ND8 (8)", "ND16 (16)", "ND32 (32)", "ND64 (64)"};
static void livend_changed(const item *it) { (void)it; feat_apply_livend(); menu_toast(feat_status(), 1800); }
static const item it_expo[] = {
 {"Exposure comp. in M", IT_TOGGLE, FL_EXP, IC_EXPOSURE, &cfg.ecm, 0,0, 0,0,0,0, ecm_changed, 0, "Lets the camera's own exposure compensation work in M (useful with Auto ISO)", 0},
 {"Sim ND (Multi Exp.)", IT_CHOICE, FL_EXP, IC_LAYERS, &live_nd, LIVEND, N(LIVEND), 0,0,0,0, livend_changed, 0, "Extends camera Multi Exp. (Auto Gain) in RAM to 4..64 frames; EEPROM untouched", 0},
 {"Sim ND auto shoot", IT_TOGGLE, FL_EXP, IC_SHUTTER_SPEED, &live_nd_auto, 0,0, 0,0,0,0, livend_changed, 0, "After shot 1, auto-confirms Next and fires remaining frames. Press any key to stop", 0},
 G9P_EXPO_ITEMS,   /* G9P */
};
static const item it_focus[] = {
 {"Snap focus", IT_SUB, FL_EXP, IC_BOLT, 0, 0,0, 0,0,0,0, 0, &pg_snap, "Ricoh GR-style preset distance focus with per-lens calibration and live DOF", snap_inf_summary},
 G9P_FOCUS_ITEMS,   /* G9P */
};
static void camui_changed(const item *it) { (void)it; feat_apply_camui(); menu_toast(feat_status(), 2000); }
static const char *const CAMACC[] = {"Stock", "S9 colours", "+ flat images", "+ black background", "+ typeface", "Full S9 (rows)"};
static const char *const THEMES[] = {"Lumix yellow", "Leica red", "Teal", "Mono"};
static const char *const COMBO[] = {"Hold MENU", "Hold DISP.", "Hold Fn1"};
static const char *const SPLASH[] = {"Off", "LED", "Screen", "LED + Screen"};   /* phase 3: cfg.splash */
static const char *const MSTYLE[] = {"NOVA", "Lumix S9"};               /* S9: */
static void s9_style_changed(const item *it) { (void)it; menu_close(); menu_open(); }   /* S9: reopen in the chosen style */
static const char *const ONOFF2[] = {"OFF", "ON"};                      /* S9: */
static const char *const S9BAR[] = {"Yellow (S9)", "Amber"};            /* S9 (build 3) */
static const char *lang_choices[NOVA_LANG_MAX + 1];
static void lang_changed(const item *it) { (void)it; i18n_tick(); pages_lang_names(); }
void pages_lang_names(void) { for (int i = 0; i <= NOVA_LANG_MAX && i < i18n_nlangs(); i++) lang_choices[i] = i18n_lang_name(i); }   /* native names the current fonts can draw */
static const item it_disp[] = {
 {"Language", IT_CHOICE, 0, IC_APPS, &cfg.lang, lang_choices, NOVA_LANG_MAX + 1, 0,0,0,0, lang_changed, 0, "Auto follows the camera's language. Translations come from NOVALANG.BIN on the card; without it NOVA stays in English", 0},
#ifndef NOVA_NO_S9                                                          /* S9: */
 {"Menu style", IT_CHOICE, 0, IC_APPS, &s9_enabled, MSTYLE, N(MSTYLE), 0,0,0,0, s9_style_changed, 0, "Lumix S9: a short MENU press opens one S9-style menu for camera settings and NOVA; holding MENU still opens this NOVA menu", 0},   /* S9: */
 {"S9 menu guide line", IT_CHOICE, 0, IC_INFO, &s9_guide, ONOFF2, N(ONOFF2), 0,0,0,0, 0, 0, "Soft keys at the bottom of the S9 menu (off = exact S9 row pitch)", 0},   /* S9: */
 {"S9 selection colour", IT_CHOICE, 0, IC_PALETTE, &s9_bar, S9BAR, N(S9BAR), 0,0,0,0, 0, 0, "Yellow as in the S9 manual art (default) or the amber of the real S9 screen", 0},   /* S9 (build 3) */
#endif
 {"Accent colour", IT_CHOICE, 0, IC_PALETTE, &cfg.theme, THEMES, N(THEMES), 0,0,0,0, theme_changed, 0, 0, 0},
 {"Open NOVA with", IT_CHOICE, 0, IC_SETTINGS, &cfg.open_combo, COMBO, N(COMBO), 0,0,0,0, 0, 0, "A short press keeps its normal camera function", 0},
 {"Status chip in live view", IT_TOGGLE, 0, IC_VISIBILITY, &cfg.hud, 0,0, 0,0,0,0, 0, 0, "Shows the active look while shooting", 0},
 {"Start-up indicator", IT_CHOICE, 0, IC_AUTO_AWESOME, &cfg.splash, SPLASH, N(SPLASH), 0,0,0,0, 0, 0, "Shows that NOVA is starting and when it is ready, then disappears by itself: a chip on the screen and / or the camera's lamp", 0},
 {"Touch control", IT_TOGGLE, 0, IC_TOUCH_APP, &menu_touch_on, 0,0, 0,0,0,0, 0, 0, "On by default: tap any row, drag to scroll, swipe from the left edge to go back. Off: NOVA's menus ignore taps (the panel still never reaches the camera while a menu is open)", 0},
 G9P_DISP_ITEMS,   /* G9P */
 {"Camera UI", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0},
 {"Camera menu theme", IT_CHOICE, FL_EXP, IC_PALETTE, &cfg.cam_accent, CAMACC, N(CAMACC), 0,0,0,0, camui_changed, 0, "Restyles the camera's own menus like recent Lumix bodies; each level adds one part", 0},
 {"Red frame while recording", IT_TOGGLE, FL_EXP, IC_VIDEOCAM, &cfg.rec_frame2, 0,0, 0,0,0,0, 0, 0, "As on recent Lumix bodies", 0},
};
extern int ucam_hud_on, ucam_ui_on;   /* usbcam.c: NOVA.CFG webcam_hud; 1 while a stream runs (refreshed by ucam_poll) */
static void act_webcam(const item *it)       /* plain On/Off: On starts the basic stream (the PC app starts 1080p itself), Off stops any */
{
    int want = *it->val;
    if (want != feat_webcam_running()) feat_webcam_toggle();
    *it->val = feat_webcam_running();
    if (want && !*it->val) menu_toast(feat_status(), 2200);   /* only a refusal is reported */
}
static const item it_tools[] = {
#ifdef NOVA_TEST
 {"Screenshot", IT_ACTION, FL_EXP, IC_SCREENSHOT_MONITOR, 0, 0,0, 0,0,0,0, act_shot, 0, "Save the screen overlay to the card as a BMP", 0},
#endif
 {"NOVA settings", IT_INFO, FL_LIVE, IC_SAVE, 0, 0,0, 0,0,0,0, 0, 0, "Saved automatically to NOVA.CFG on the card (shortly after a change, once the menu is closed) and read at start-up", inf_cfg},
 {"Reset NOVA settings", IT_ACTION, FL_DANGER, IC_RESTART_ALT, 0, 0,0, 0,0,0,0, act_reset, 0, "Every NOVA setting back to its default and switched off; deletes NOVA.CFG", 0},
 {"USB webcam", IT_TOGGLE, FL_EXP, IC_USB, &ucam_ui_on, 0,0, 0,0,0,0, act_webcam, 0, "Streams the camera picture over USB to the GX80 Webcam app on the PC", 0},
 {"Webcam: camera HUD (experimental)", IT_TOGGLE, FL_EXP, IC_USB, &ucam_hud_on, 0,0, 0,0,0,0, 0, 0, "Adds the camera's HDMI on-screen info to the webcam picture. Experimental: may stop the stream after some seconds. Without HUD is the stable mode", 0},
 G9P_TOOLS_ITEMS,   /* G9P */
};
static const char *inf_shots(const item *it) { (void)it; static char b[16]; fmt_int(b, (int)p_peek32(0x41e04)); return b; }
static const char *inf_fw(const item *it) { (void)it; return "1.2 + loader v6"; }
static const char *inf_ver(const item *it) { (void)it; return NOVA_VERSION; }
static const item it_about[] = {
 {"NOVA", IT_INFO, 0, IC_AUTO_AWESOME, 0, 0,0, 0,0,0,0, 0, 0, "Runs from the SD card, in RAM only. Battery out = gone.", inf_ver},
 {"Firmware", IT_INFO, 0, IC_MEMORY, 0, 0,0, 0,0,0,0, 0, 0, 0, inf_fw},
 {"Shutter count", IT_INFO, 0, IC_PHOTO_CAMERA, 0, 0,0, 0,0,0,0, 0, 0, "Releases counted by the camera since it was made", inf_shots},
};
static const page pg_looks = {"Looks", IC_PALETTE, it_looks, N(it_looks), curve_panel};
static const page pg_video = {"Video", IC_VIDEOCAM, it_video, N(it_video), 0};
static const page pg_expo = {"Exposure", IC_EXPOSURE, it_expo, N(it_expo), 0};
static const page pg_focus = {"Focus", IC_CENTER_FOCUS_STRONG, it_focus, N(it_focus), 0};
static const page pg_over = {"Overlays", IC_GRID_ON, it_over, N(it_over), 0};
static const page pg_disp = {"Interface", IC_MONITOR, it_disp, N(it_disp), 0};
static const page pg_tools = {"Tools", IC_BUILD, it_tools, N(it_tools), 0};
static const page pg_about = {"About", IC_INFO, it_about, N(it_about), 0};
static const page *const TABS[] = {&pg_looks, &pg_post, &pg_video, &pg_expo, &pg_focus, &pg_over, &pg_disp, &pg_tools, &pg_about};
static void theme_changed(const item *it)
{
    (void)it;
    static const u32 acc[] = { RGB(255,196,0), RGB(226,36,44), RGB(40,200,190), RGB(236,236,240) };
    static const u32 acct[] = { RGB(20,16,0), RGB(255,255,255), RGB(0,24,22), RGB(16,16,18) };
    T.accent = acc[cfg.theme]; T.accent_text = acct[cfg.theme];
    T.bg = (T.bg & 0xffffff) | ((u32)(cfg.opacity * 255 / 100) << 24);
}
void pages_luts_changed(void) { browsers_init(); }   /* b21: card LUTs rescanned (feat.c) */
void pages_init(void)
{
    pages_lang_names();
    browsers_init();
    theme_changed(0);
    menu_init(TABS, N(TABS));
    s9_init();                                                              /* S9: */
}
