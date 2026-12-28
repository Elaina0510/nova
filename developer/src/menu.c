/* NOVA menu engine, restyled after the M-Film film OS (ml-dev/filmos: fos_ui.c, fos_pages.c, fos_shelf.c).
 *
 * Screens: Home (the loaded film on a card, the sections as big rows), settings pages (any page of pages.c: list with
 * toggles / choices / sliders / sub-pages, selection highlight with an amber bar, preview card, help line), the film
 * shelf (canisters on a lit stage) and film detail, the Live LUT browser (list + colour chart of the LUT), tools that
 * draw themselves (menu_run_app). Everything is drawn band by band through gfx.c; what is expensive is worked out in
 * menu_tick, once per frame. Touch: tap = select + activate, drags scroll (with a short glide), sliders follow the
 * finger, the shelf follows horizontal swipes. Keys: arrows, SET (K_MENU), Fn2 back, DISP peek, dial = next. */
#include "menu.h"
#include "i18n.h"
#include "lutc.h"
#include "ui.h"
#include "can.h"
#include "feat.h"
#include "lutgroups.h"
#include "s9menu.h"                                 /* S9: */
theme T = { RGBA(16,16,19,246), RGB(24,24,28), RGB(30,30,35), RGB(48,48,56), RGB(242,242,245), RGB(150,150,160),
            RGB(255,196,0), RGB(20,16,0), RGB(255,122,69), RGB(95,211,141), RGB(58,58,66) };
int menu_smooth = 1, ui_lut_strength = 100;
int fmt_int(char *d, int v) { char t[12]; int n = 0, neg = v < 0; u32 u = neg ? (u32)-v : (u32)v; do { t[n++] = '0' + u % 10; u /= 10; } while (u); int k = 0; if (neg) d[k++] = '-'; while (n) d[k++] = t[--n]; d[k] = 0; return k; }
int fmt_hex(char *d, u32 v, int digits) { for (int i = 0; i < digits; i++) { u32 x = (v >> (4 * (digits - 1 - i))) & 15; d[i] = x < 10 ? '0' + x : 'a' + x - 10; } d[digits] = 0; return digits; }
char *s_cat_raw(char *d, const char *s) { while (*d) d++; while ((*d = *s++)) d++; return d; }
char *s_catn(char *d, const char *s, const char *end)
{
    while (d < end - 1 && *d) d++;
    char *from = d;
    while (*s && d < end - 1) *d++ = *s++;
    if (*s && ((u8)*s & 0xc0) == 0x80) { while (d > from && ((u8)d[-1] & 0xc0) == 0x80) d--; if (d > from) d--; }
    if (d < end) *d = 0;
    return d;
}
static int s_has(const char *s, const char *w) { for (; s && *s; s++) { int i = 0; while (w[i] && s[i] && (s[i] | 32) == (w[i] | 32)) i++; if (!w[i]) return 1; } return 0; }
static void upper(char *d, const char *s, int n) { g_upper(d, s, n); }   /* phase 4: translated first (gfx.c) */
#define ABS(v) ((v) < 0 ? -(v) : (v))
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
/* ---------------------------------------------------------------- layout (fos_pages.c; touch pass night 4: touch-first) */
#define P_X 12
#define P_W 468
#define LIST_Y (TOP_HIT + 2)
#define LIST_BOT_KEYS 438                         /* key hints visible (last input from the keys) */
#define LIST_BOT_TOUCH 474                        /* touch: the hint row is hidden, the list runs to the bottom */
#define LIST_H (list_bot() - LIST_Y)
#define ROW_H 86                                  /* settings rows: 86 px (7.3 mm), the whole row is the target */
#define LROW_H 84                                 /* Live LUT rows */
#define HDR_H 44
#define PV_X 492
#define PV_Y LIST_Y
#define PV_W 216
#define PV_H (list_bot() - LIST_Y)
#define EDGE_W 36                                 /* a horizontal drag starting this close to the left edge = back */
#define DRAG_TH 10
#define CARD_X 24
#define CARD_Y 52
#define CARD_W 268
#define CARD_H 378
#define HC_X 16                                   /* home: film card and tile grid */
#define HC_Y LIST_Y
#define HC_W 200
#define HC_H (HOME_BOT - LIST_Y)
#define HOME_BOT 434
#define HG_X 228
#define HG_W 480
#define GAP 12
#define HOME_X 312
#define HOME_W 384
#define FLOOR_Y 262
#define DOTS_Y 290
#define BRAND_Y 320
#define NAME_Y 366
#define DESC_Y 392
#define CHIPS_Y 406
#define TABS_Y 56
/* ---------------------------------------------------------------- state */
enum { SC_HOME, SC_PAGE, SC_SHELF, SC_DETAIL, SC_LUT, SC_APP };
enum { SK_SHELF, SK_LUT, SK_PAGES };
enum { SECT_FINETUNE = 100 };
#define PROC(i) ((i) | 0x1000)                   /* a film OS line icon rather than a Material one */
typedef struct { const char *title, *sub; int icon, kind, tabs[3], ntabs; } section;
static section sects[12]; static int nsects, looks_tab = -1;
static const page *const *g_tabs; static int g_ntabs, g_open, compact;
static int peek_active, peek_saved_look, peek_saved_lut;
static int m_last_sel, m_last_sp = -1, m_last_n, m_last_compact;
static const item *m_last_picker; static int m_last_pick_sel, m_last_pick_pend;
typedef struct { int scr, sect; const page *pg; int sel, scroll; } frame;
static frame stk[10]; static int sp;
static u32 now, last_tick, opened_at, tr_t0; static int tr_on, m_prewarm;
static void (*app_draw)(int x, int y, int w, int h, u32 now); static int (*app_key)(u32 k);
static u32 accent_src = 1, accent_set;
/* a list: rows of mixed height, a selection with a gliding highlight, scrolling with a short glide */
#define MAXR 400
typedef struct { int n, x, w, top, vis; short h[MAXR]; int y[MAXR + 1]; int sel; spring scroll, hl, hlh; int scroll_to, fling; } list_t;   /* fling: px/s of momentum */
static list_t L;                                  /* the list of the current screen (home, page, LUT) */
/* the settings view */
typedef struct { const item *it; const page *pg; short idx; } vrow;
static vrow vr[MAXR]; static int nvr; static const char *v_title, *v_sub; static spring knob[MAXR]; static u32 help_t0;
static item hdr_items[4];
/* LUT browser rows */
enum { LR_OFF, LR_STRENGTH, LR_MODE, LR_HEADER, LR_LUT, LR_BASE, LR_CAT, LR_CATSET };
static unsigned char lr_kind[MAXR]; static short lr_val[MAXR]; static int nlr; static const item *lut_mode_item;
static int lut_level, lut_cat, lut_set_from;      /* Live LUT: 0 = category page, 1 = a category's LUT list, 2 = settings */
/* shelf */
static int sh_list[160], sh_n, sh_group, sh_target, sh_group_at[SH_COUNT], sh_nudge, sh_loading; static u32 sh_load_t0;
static const int shelf_order[SH_COUNT] = { SH_FAVOR, SH_RECENT, SH_COLOUR, SH_SLIDE, SH_BW, SH_CINE, SH_LUMIX, SH_CREATIVE, SH_CARD };   /* tab / cycle order: Favourites first */
static spring sh_pos, sh_drop; static int sh_drop_dir;
/* recent films come from feat.c now (feat_recent_*, persisted in NOVA.CFG) */
static int chip_w[3], chip_x[3], chip_vx[3];
/* detail */
static int dt_film, dt_focus; static spring dt_spin;
/* home */
static spring home_spin;
/* sheets: choice picker and "are you sure" */
static const item *picker, *confirm; static int pick_sel; static spring sheet;
/* touch pass: the adjust sheet (numbers: big - / + with hold-to-repeat, a wide slider), picker layout, pending choice */
static const item *adj;                                    /* the number being adjusted (the Live LUT opacity uses lut_op_item) */
static int pick_cols, pick_chip_w, pick_list, pick_pend = -1, conf_focus;
static spring sh_scroll; static int sh_scroll_to, sh_fling;  /* long picker list: scroll in px (spring + fling) */
/* touch */
enum { M_NONE, M_SCROLL, M_SHELF, M_SHELFV, M_EDGE, M_SWIPE, M_SCRUB, M_SLIDER, M_SHEET };
static struct { int down, drag, axis, x0, y0, x, y, lx, ly, start, mode, id, kind, sval, repeated, nrep; u32 t0, lt, tn, next; int vel; } tc;
static int touch_mode;                               /* 1 after a touch, 0 after a key: decides whether the key hints show */
static u32 tap_t; static int tap_x = -1, tap_y;           /* last tap that changed the screen (two quick taps must not fall through) */
static int list_bot(void) { return touch_mode ? LIST_BOT_TOUCH : LIST_BOT_KEYS; }
static int home_ft;                                  /* home: the key cursor is on the card's Fine-tune button */
/* LUT preview */
static int lp_idx = -2, lp_want = -1; static u32 lp_t; static u32 lp_patch[24], lp_orig[24], lp_wedge[11]; static int lp_ok;
static const char *toast_pending;
/* ---------------------------------------------------------------- helpers */
static int selectable(const item *it) { return it && it->type != IT_HEADER; }
static void value_text_n(const item *it, char *b, const char *end)      /* end: at least 24 bytes after b */
{
    b[0] = 0;
    if (it->info) { const char *s = it->info(it); if (s) s_catn(b, s, end); return; }
    if (it->type == IT_TOGGLE && it->val) s_catn(b, *it->val ? "On" : "Off", end);
    else if (it->type == IT_CHOICE && it->val && it->choices) s_catn(b, it->choices[clampi(*it->val, 0, it->nch - 1)], end);
    else if (it->type == IT_INT && it->val) { if (*it->val > 0 && it->min < 0) s_catn(b, "+", end); fmt_int(b + (b[0] ? 1 : 0), *it->val); if (it->unit) s_catn(b, it->unit, end); }
}
#define value_text(it, b) value_text_n((it), (b), (b) + sizeof(b) + 0 * sizeof(char[__builtin_types_compatible_p(__typeof__(b), char *) ? -1 : 1]))
static void change(const item *it, int d)
{
    if (!it || !it->val) return;
    if (it->type == IT_TOGGLE) *it->val = !*it->val;
    else if (it->type == IT_CHOICE) *it->val = (*it->val + d + it->nch) % it->nch;
    else if (it->type == IT_INT) { int v = *it->val + d * (it->step ? it->step : 1); if (v < it->min) v = it->min; if (v > it->max) v = it->max; if (v == *it->val) return; *it->val = v; }
    else return;
    if (it->changed) it->changed(it);
}
static const char *film_name(int f) { if (f <= 0) return "Camera style"; const filmspec *s = can_spec(f); return s->stock[0] ? s->stock : look_get(f)->name; }
static const char *film_brand(int f) { const filmspec *s = can_spec(f); return f > n_looks ? "MY LOOKS" : s->brand; }
void menu_toast(const char *m, u32 ms) { if (g_open) ui_toast_show(m, ms, now); else if (s9_is_open()) s9_toast(m, ms); else feat_note(m, ms); }   /* S9: */    /* closed: the HUD chip shows it */
static void go_transition(void) { tr_on = 1; tr_t0 = now; }
static int is_wide_int(const item *it) { int st = it->step ? it->step : 1; return (it->max - it->min) / st > 40; }
/* ---------------------------------------------------------------- the list engine */
static void list_layout(int n, int x, int w, int top, int vis)
{
    L.n = n; L.x = x; L.w = w; L.top = top; L.vis = vis; L.y[0] = 0;
    for (int i = 0; i < n; i++) L.y[i + 1] = L.y[i] + L.h[i];
}
static int list_max_scroll(void) { int m = L.y[L.n] - L.vis; return m > 0 ? m : 0; }
static void list_show(int i, int snap)
{
    int t = L.scroll_to, top = L.y[i], bot = L.y[i + 1];
    if (i > 0 && L.h[i - 1] == HDR_H && top - HDR_H < t) top -= HDR_H;
    if (top < t) t = top; if (bot > t + L.vis) t = bot - L.vis;
    t = clampi(t, 0, list_max_scroll()); L.scroll_to = t; L.fling = 0;
    if (snap) { L.scroll.x = t << 16; L.scroll.v = 0; L.hl.x = L.y[i] << 16; L.hlh.x = L.h[i] << 16; L.hl.v = L.hlh.v = 0; }
}
static int list_ok(int i);
static void list_move(int dir, int wrap)
{
    int s = L.sel, guard = 0;
    do { s += dir; if (s < 0 || s >= L.n) { if (!wrap) return; s = (s + L.n) % L.n; } } while (!list_ok(s) && ++guard < L.n);
    L.sel = s; list_show(s, 0); help_t0 = now;
}
/* momentum: the list keeps the finger's speed and slows down (tau 330 ms); past either end the speed dies within ~40 ms
 * and the spring pulls the list back (rubber band) */
static int fling_step(spring *sc, int *fling, int *to, int mx, int dt)
{
    int pm = *fling * dt, x = sc->x + (pm / 1000) * 65536 + (pm % 1000) * 65536 / 1000, pos = x >> 16,   /* no 64-bit division on the camera */ over = pos < 0 ? -pos : pos > mx ? pos - mx : 0;
    *fling -= *fling * dt / (over ? 40 : 330); if (over > 70) *fling = 0;
    sc->x = x; sc->v = 0; if (*fling > -25 && *fling < 25) *fling = 0;
    *to = clampi(pos, 0, mx); return 1;
}
static int list_tick(int dt)
{
    int m = 0, held = tc.down && tc.mode == M_SCROLL;
    if (L.fling && !held) m |= fling_step(&L.scroll, &L.fling, &L.scroll_to, list_max_scroll(), dt);
    else if (!held) m |= spring_step(&L.scroll, L.scroll_to << 16, dt, 620, 100);
    m |= spring_step(&L.hl, L.y[L.sel] << 16, dt, 720, 100);
    m |= spring_step(&L.hlh, L.h[L.sel] << 16, dt, 720, 100);
    return m;
}
static int list_row_at(int y) { int sy = (L.scroll.x >> 16) + y - L.top; for (int i = 0; i < L.n; i++) if (sy >= L.y[i] && sy < L.y[i + 1]) return i; return -1; }
/* ---------------------------------------------------------------- sections */
static int tab_of(const char *w) { for (int i = 0; i < g_ntabs; i++) if (s_has(g_tabs[i]->title, w)) return i; return -1; }
static void add_sect(const char *title, const char *sub, int icon, int kind, int t0, int t1)
{
    section *s = &sects[nsects++]; s->title = title; s->sub = sub; s->icon = icon; s->kind = kind; s->ntabs = 0;
    if (t0 >= 0) s->tabs[s->ntabs++] = t0; if (t1 >= 0) s->tabs[s->ntabs++] = t1;
}
void menu_init(const page *const *tabs, int n)
{
    g_tabs = tabs; g_ntabs = n; nsects = 0; can_init(); ui_init();
    looks_tab = tab_of("look");
    int used[16], tp = tab_of("colour & fx"), tv = tab_of("video"), te = tab_of("expo"), tf = tab_of("focus"), to = tab_of("overlay"), ti = tab_of("interface"), tt = tab_of("tool"), ta = tab_of("about");
    if (ti < 0) ti = tab_of("display");
    for (int i = 0; i < 16; i++) used[i] = 0;
    add_sect("Film Simulation", 0, PROC(ICON_FILM), SK_SHELF, looks_tab, -1);
    add_sect("Live LUT", 0, PROC(ICON_LUT), SK_LUT, looks_tab, -1);
    if (tp >= 0) { add_sect("Colour & FX", "HSL, film borders and date stamp", IC_PALETTE, SK_PAGES, tp, -1); used[tp] = 1; }
    if (looks_tab >= 0) used[looks_tab] = 1;
    if (tv >= 0) { add_sect("Video", "Recording limits, hidden bitrates, audio", IC_VIDEOCAM, SK_PAGES, tv, -1); used[tv] = 1; }
    if (te >= 0 || tf >= 0) { add_sect(te >= 0 && tf >= 0 ? "Exposure & Focus" : te >= 0 ? "Exposure" : "Focus", "Exposure in M, Auto ISO, AF point scope", IC_EXPOSURE, SK_PAGES, te >= 0 ? te : tf, te >= 0 ? tf : -1); if (te >= 0) used[te] = 1; if (tf >= 0) used[tf] = 1; }
    if (to >= 0) { add_sect("Overlays", "Frame guides and safe area", IC_CROP_FREE, SK_PAGES, to, -1); used[to] = 1; }
    if (ti >= 0) { add_sect("Interface", "How NOVA looks, opens and behaves", IC_TUNE, SK_PAGES, ti, -1); used[ti] = 1; }
    for (int i = 0; i < n && i < 16 && nsects < 10; i++) if (!used[i] && i != tt && i != ta) { add_sect(tabs[i]->title, 0, tabs[i]->icon, SK_PAGES, i, -1); used[i] = 1; }
    if (tt >= 0) add_sect("Tools", "Settings file, USB webcam, camera settings", IC_BUILD, SK_PAGES, tt, -1);
    if (ta >= 0) add_sect("About", "Version, firmware and this camera", PROC(ICON_INFO), SK_PAGES, ta, -1);
    sp = 0; stk[0].scr = SC_HOME; stk[0].sel = 0; stk[0].scroll = 0;
    for (int g = 0; g < SH_COUNT; g++) sh_group_at[g] = -1;
}
int menu_is_open(void) { return g_open || s9_is_open(); }   /* S9: */
int menu_compact(void) { return g_open && compact && !picker && !confirm && !adj; }
static void enter(int fresh);
static void (*s9_ret)(int);                         /* S9: set while a NOVA screen runs on behalf of the S9 menu */
static void s9_return(int closed) { void (*r)(int) = s9_ret; s9_ret = 0; g_open = 0; app_draw = 0; picker = confirm = 0; adj = 0; sp = 0; if (r) r(closed); }   /* S9: */
static int force_classic;                           /* S9 (build 3): held MENU opens this menu even in the S9 style */
void menu_open_classic(void) { force_classic = 1; menu_open(); force_classic = 0; }
void menu_open(void)
{
    if (s9_enabled && !s9_ret && !force_classic) { s9_open(); return; }   /* S9: the S9-style menu replaces this one */
    g_open = 1; opened_at = now; picker = confirm = 0; adj = 0; compact = 0; peek_active = 0; tc.down = 0; m_last_sp = -1;
    sheet.x = sheet.v = 0; enter(0); home_spin.x = -Q16(1) / 4;
}
void menu_close(void) { g_open = 0; picker = confirm = 0; adj = 0; app_draw = 0; if (stk[sp].scr == SC_APP) sp--;
    if (peek_active) { peek_active = 0; if (cfg.look != peek_saved_look) { cfg.look = peek_saved_look; feat_look_defer(); } if (cfg.lut != peek_saved_lut) { feat_lut_select(peek_saved_lut); lp_idx = -2; } } compact = 0;
    if (s9_ret) s9_return(1); else if (s9_is_open()) s9_close(); }   /* S9: */
void menu_run_app(void (*draw)(int, int, int, int, u32), int (*key)(u32))
{
    if (draw && !g_open && s9_is_open()) { g_open = 1; opened_at = now - 1000; sp = 0; stk[0].scr = SC_HOME; s9_ret = s9_back_from_nova; }   /* S9: a tool started from the S9 menu */
    app_draw = draw; app_key = key;
    if (draw && sp + 1 < 10) { stk[sp].sel = L.sel; stk[sp].scroll = L.scroll_to; sp++; stk[sp].scr = SC_APP; go_transition(); }
}
/* ---------------------------------------------------------------- building screens */
static int item_hidden(const item *it)
{
    if (!it) return 0;
    if (it->val == &still_date_style && !still_date) return 1;
    if (it->val == &still_glow_str && !still_glow) return 1;
    return 0;
}
static void view_add(const item *it, const page *pg, int idx) { if (!item_hidden(it) && nvr < MAXR) { vr[nvr].it = it; vr[nvr].pg = pg; vr[nvr].idx = (short)idx; nvr++; } }
static int skip_in_finetune(const item *it)
{
    if (it->type == IT_SUB && it->sub && s_has(it->sub->title, "librar")) return 1;   /* the look and LUT browsers: the shelf and Live LUT replace them */
    return s_has(it->label, "LUT");                                                    /* LUT settings live in Live LUT */
}
static int knob_of(const item *it) { int r = it->max - it->min; if (r <= 0) r = 1; return (((clampi(*it->val, it->min, it->max) - it->min) << 12) / r) << 4; }
static void build_view(frame *f)
{
    nvr = 0; v_sub = 0;
    if (f->pg) { const page *p = f->pg; v_title = p->title; v_sub = p->sub; for (int i = 0; i < p->n; i++) view_add(&p->items[i], p, i); }
    else if (f->sect == SECT_FINETUNE) {
        v_title = "Fine-tune"; v_sub = "Strength, tone and colour on top of the film";
        if (looks_tab >= 0) { const page *p = g_tabs[looks_tab]; for (int i = 0; i < p->n; i++) if (!skip_in_finetune(&p->items[i])) view_add(&p->items[i], p, i); }
        while (nvr && vr[nvr - 1].it->type == IT_HEADER) nvr--;
    } else {
        const section *s = &sects[f->sect]; v_title = s->title; v_sub = s->sub;
        for (int k = 0; k < s->ntabs; k++) { const page *p = g_tabs[s->tabs[k]];
            if (k) { item *h = &hdr_items[k]; h->label = p->title; h->type = IT_HEADER; h->icon = -1; view_add(h, p, -1); }
            for (int i = 0; i < p->n; i++) view_add(&p->items[i], p, i); }
        if (s->ntabs == 1 && g_tabs[s->tabs[0]]->sub) v_sub = g_tabs[s->tabs[0]]->sub;
    }
    static char sub[96];
    if (!v_sub) { sub[0] = 0; int k = 0; for (int i = 0; i < nvr && k < 3; i++) if (vr[i].it->type != IT_HEADER) { if (k) s_cat(sub, ", "); s_cat(sub, tr(vr[i].it->label)); k++; } v_sub = sub; }   /* phase 4: the labels translated */
    for (int i = 0; i < nvr; i++) { L.h[i] = vr[i].it->type == IT_HEADER ? HDR_H : ROW_H; const item *it = vr[i].it; knob[i].x = it->type == IT_TOGGLE && it->val && *it->val ? Q16(1) : 0; knob[i].v = 0;
        if (it->type == IT_INT && it->val && !is_wide_int(it)) knob[i].x = knob_of(it); }
    list_layout(nvr, P_X, P_W, LIST_Y, LIST_H);
}
static int lut_cat_count(int cat)
{
    if (cat == -2) return fav_lut_count();
    int n = 0;
    for (int i = 0; i < n_luts; i++) n += (cat == -1 ? lut_group[i] == LUT_GROUP_CARD : lut_group[i] == cat);
    return n;
}
static int lut_in_cat(int i, int cat)
{
    if (cat == -2) return fav_lut(i);
    if (cat == -1) return lut_group[i] == LUT_GROUP_CARD;
    return lut_group[i] == cat;
}
static void build_lut_cat(void)                         /* category page: Settings at the top, then Favourites, On the card, each built-in group */
{
    int n = 0;
    lr_kind[n] = LR_CATSET; lr_val[n] = 0; n++;         /* Settings pinned to the top */
    lr_kind[n] = LR_CAT; lr_val[n] = -2; n++;           /* Favourites (always shown, so it is clear where favourites live) */
    if (lut_cat_count(-1) > 0) { lr_kind[n] = LR_CAT; lr_val[n] = -1; n++; }
    for (int g = 0; g < N_LUT_GROUPS; g++) if (g != LUT_GROUP_CARD && lut_cat_count(g) > 0) { lr_kind[n] = LR_CAT; lr_val[n] = (short)g; n++; }
    nlr = n;
}
static void build_lut_list(void)                        /* one category's LUTs, under a header with its name and count */
{
    int n = 0;
    lr_kind[n] = LR_HEADER; lr_val[n] = (short)lut_cat; n++;
    for (int i = 0; i < n_luts && n < MAXR - 1; i++) if (lut_in_cat(i, lut_cat)) { lr_kind[n] = LR_LUT; lr_val[n] = (short)i; n++; }
    nlr = n;
}
static void build_lut_set(void)                         /* Off / Opacity / Input base / [LUT mode] */
{
    int n = 0;
    lr_kind[n] = LR_OFF; n++; lr_kind[n] = LR_STRENGTH; n++; lr_kind[n] = LR_BASE; n++; if (lut_mode_item) { lr_kind[n] = LR_MODE; n++; }
    nlr = n;
}
static void build_lut(void)
{
    lut_mode_item = 0;
    if (looks_tab >= 0) { const page *p = g_tabs[looks_tab]; for (int i = 0; i < p->n; i++) if (p->items[i].type == IT_CHOICE && s_has(p->items[i].label, "LUT")) lut_mode_item = &p->items[i]; }
    if (lut_level == 0) build_lut_cat(); else if (lut_level == 2) build_lut_set(); else build_lut_list();
    for (int i = 0; i < nlr; i++) L.h[i] = lr_kind[i] == LR_HEADER ? HDR_H : lr_kind[i] == LR_LUT ? LROW_H : ROW_H;
    list_layout(nlr, P_X, P_W, LIST_Y, LIST_H);
}
static void build_home(void)
{
    for (int i = 0; i < nsects; i++) L.h[i] = 1;                     /* touch pass: a grid of tiles; the list only carries the cursor */
    list_layout(nsects, HG_X, HG_W, 0, 1000); home_ft = 0;
}
static int list_ok(int i)
{
    switch (stk[sp].scr) { case SC_PAGE: return selectable(vr[i].it); case SC_LUT: return lr_kind[i] != LR_HEADER; default: return 1; }
}
/* the shelves */
static int film_cmp(int a, int b);
static int shelf_of(int f) { if (f > n_looks) return SH_CARD; if (f == 0) return SH_LUMIX; return can_spec(f)->shelf; }
static int shelf_fill(int g, int want)
{
    int at = 0; sh_group = g; sh_n = 0;
    if (g == SH_FAVOR) { for (int f = 0; f <= look_count() && sh_n < 160; f++) if (fav_film(f)) { if (f == want) at = sh_n; sh_list[sh_n++] = f; } return at; }
    if (g == SH_RECENT) { for (int i = 0; i < feat_recent_count(); i++) { int rf = feat_recent_get(i); if (rf == want) at = sh_n; sh_list[sh_n++] = rf; } return at; }
    if (g == SH_LUMIX) { if (want == 0) at = 0; sh_list[sh_n++] = 0; }
    for (int f = 1; f <= look_count() && sh_n < 160; f++) if (shelf_of(f) == g) sh_list[sh_n++] = f;
    for (int i = 1; i < sh_n; i++) { int v = sh_list[i], j = i; while (j > 0 && film_cmp(sh_list[j - 1], v) > 0) { sh_list[j] = sh_list[j - 1]; j--; } sh_list[j] = v; }
    for (int i = 0; i < sh_n; i++) if (sh_list[i] == want) at = i;
    return at;
}
static int brand_rank(const char *b)
{
    static const char *const order[] = { "KODAK", "FUJIFILM", "CINESTILL", "ILFORD", "AGFA", "LOMOGRAPHY", "ROLLEI", "POLAROID", "NOVA LAB", "LUMIX" };
    for (int i = 0; i < 10; i++) { const char *a = order[i], *q = b; while (*a && *a == *q) a++, q++; if (!*a && !*q) return i; } return 10;
}
static int film_cmp(int a, int b)                 /* shelf order: brand as M-Film's shelf (Kodak first), then stock, then source */
{
    if (!a || !b) return a ? 1 : b ? -1 : 0;
    const filmspec *x = can_spec(a), *y = can_spec(b); int r = brand_rank(x->brand) - brand_rank(y->brand); if (r) return r;
    const char *p = x->stock, *q = y->stock; while (*p && *p == *q) p++, q++; if (*p != *q) return (u8)*p - (u8)*q;
    return a - b;
}
static int shelf_visible(int g) { if (g == SH_FAVOR) return 1;                 /* always shown: an empty Favourites shelf reads "no favourites yet" */ if (g == SH_RECENT) return 1;                 /* recent is 常驻 too: shown even when empty */ if (g == SH_CARD) return look_count() > n_looks; return 1; }
static void chips_layout(void)
{
    static const char *lab[3] = { "ISO", "PROCESS", "TYPE" }; const char *wide[3] = { "3200", "ECN-2", "Formula" }; int total = 0;
    for (int i = 0; i < 3; i++) { chip_w[i] = g_textb_w(&F_XS, lab[i], 24) + g_textb_w(&F_MDB, wide[i], 0) + 32; total += chip_w[i] + (i ? 10 : 0); }
    int x = 360 - total / 2; for (int i = 0; i < 3; i++) { chip_x[i] = x; chip_vx[i] = x + 12 + g_textb_w(&F_XS, lab[i], 24) + 8; x += chip_w[i] + 10; }
}
static void shelf_enter(void)
{
    int f = cfg.look; if (f < 0 || f > look_count()) f = 0;
    sh_target = feat_recent_count() ? shelf_fill(SH_RECENT, f) : 0;
    if (!feat_recent_count() || sh_list[sh_target] != f) sh_target = shelf_fill(f || feat_recent_count() ? shelf_of(f) : SH_COLOUR, f);
    sh_pos.x = (sh_target << 16) - Q16(6) / 10; sh_pos.v = 0; sh_drop.x = sh_drop.v = 0; sh_nudge = 0; sh_loading = 0; chips_layout();
}
static void shelf_switch(int dir)
{
    int g = sh_group, guard = 0; sh_group_at[g] = sh_target;
    int idx = 0; for (int i = 0; i < SH_COUNT; i++) if (shelf_order[i] == g) { idx = i; break; }
    do { idx = (idx + dir + SH_COUNT) % SH_COUNT; g = shelf_order[idx]; } while (!shelf_visible(g) && ++guard < SH_COUNT);
    int cur = cfg.look; int at = shelf_fill(g, cur);
    sh_target = sh_group_at[g] >= 0 && sh_group_at[g] < sh_n ? sh_group_at[g] : at;
    sh_pos.x = sh_target << 16; sh_pos.v = 0; sh_drop.x = Q16(1); sh_drop.v = 0; sh_drop_dir = dir;
}
static void load_film(int f, int record)
{
    feat_film_loading(); cfg.look = f;
    if (menu_is_open()) feat_look_defer(); else feat_apply_look();   /* b28: never apply from the key handler */
    if (record && f > 0) { feat_recent_add(f); feat_recent_touch(); }   /* Try live passes record = 0: it must not enter the RECENT shelf */
}
/* screen entry; fresh = 1 when pushed (not returning) */
static void enter(int fresh)
{
    frame *f = &stk[sp];
    switch (f->scr) {
    case SC_HOME: build_home(); break;
    case SC_PAGE: build_view(f); break;
    case SC_LUT: if (fresh) lut_level = 0; build_lut(); break;
    case SC_SHELF: if (fresh) shelf_enter(); break;
    case SC_DETAIL: dt_spin.x = -Q16(1) / 5; dt_spin.v = 0; dt_focus = 0; break;
    default: break;
    }
    if (f->scr == SC_HOME || f->scr == SC_PAGE || f->scr == SC_LUT) {
        L.sel = clampi(f->sel, 0, L.n ? L.n - 1 : 0);
        if (fresh) { L.sel = 0;
            if (f->scr == SC_LUT) {
                if (lut_level == 0) { for (int i = 0; i < nlr; i++) if (lr_kind[i] == LR_CAT) { L.sel = i; break; } }   /* land on Favourites, not Settings */
                else for (int i = 0; i < nlr; i++) if (lr_kind[i] == LR_LUT && lr_val[i] == cfg.lut - 1) L.sel = i;
            } }
        if (L.n) { int g = 0; while (!list_ok(L.sel) && g++ < L.n) L.sel = (L.sel + 1) % L.n; }
        L.scroll_to = fresh ? 0 : f->scroll; if (L.n) list_show(L.sel, 1);
    }
    help_t0 = now; tc.down = 0; compact = 0; m_prewarm = 1;
}
static void push(int scr, int sect, const page *pg)
{
    if (sp + 1 >= 10) return;
    stk[sp].sel = L.sel; stk[sp].scroll = L.scroll_to; sp++;
    stk[sp].scr = scr; stk[sp].sect = sect; stk[sp].pg = pg; stk[sp].sel = 0; stk[sp].scroll = 0;
    enter(1); go_transition();
}
static void refresh_view_keep_sel(void)
{
    if (stk[sp].scr != SC_PAGE) return;
    const item *cur = (L.n && L.sel < nvr) ? vr[L.sel].it : 0;
    build_view(&stk[sp]);
    int ns = 0;
    if (cur) for (int i = 0; i < nvr; i++) if (vr[i].it == cur) { ns = i; break; }
    L.sel = clampi(ns, 0, L.n ? L.n - 1 : 0);
    if (L.n) { int g = 0; while (!list_ok(L.sel) && g++ < L.n) L.sel = (L.sel + 1) % L.n; list_show(L.sel, 1); }
    m_prewarm = 1;
}
static void maybe_refresh_cond(const item *it)
{
    if (!it || stk[sp].scr != SC_PAGE) return;
    if (it->val == &still_date || it->val == &still_glow || (it->type == IT_ACTION && s_has(it->label, "Still FX")))
        refresh_view_keep_sel();
}
static void pop(void)
{
    int was_detail = stk[sp].scr == SC_DETAIL;
    if (stk[sp].scr == SC_APP) app_draw = 0;
    if (s9_ret && sp <= 1) { s9_return(0); return; }
    if (sp == 0) { menu_close(); return; }
    sp--; enter(0);
    if (was_detail && stk[sp].scr == SC_SHELF && sh_group == SH_FAVOR) {
        int at = shelf_fill(SH_FAVOR, dt_film);
        if (sh_n == 0) { sh_target = 0; shelf_switch(1); }
        else { sh_target = clampi(at, 0, sh_n - 1); sh_pos.x = sh_target << 16; sh_pos.v = 0; }
    }
    go_transition();
}   /* S9: */
static void home(void) { if (s9_ret) { s9_return(0); return; } app_draw = 0; sp = 0; enter(0); go_transition(); }   /* S9: */
static void open_section(int i)
{
    if (i < 0 || i >= nsects) return;
    if (sects[i].kind == SK_SHELF) push(SC_SHELF, i, 0); else if (sects[i].kind == SK_LUT) push(SC_LUT, i, 0); else push(SC_PAGE, i, 0);
}
/* S9: */
const page *const *menu_pages(int *n) { *n = g_ntabs; return g_tabs; }
void menu_delegate(int what, const page *pg, void (*ret)(int))
{
    g_open = 1; opened_at = now - 1000; picker = confirm = 0; adj = 0; compact = 0; peek_active = 0; tc.down = 0; m_last_sp = -1; sheet.x = sheet.v = 0; app_draw = 0;
    sp = 0; stk[0].scr = SC_HOME; stk[0].sel = 0; stk[0].scroll = 0; s9_ret = ret;
    int k = what == 0 ? SK_SHELF : SK_LUT;
    if (what == 2) { push(SC_PAGE, -1, pg); return; }
    for (int i = 0; i < nsects; i++) if (sects[i].kind == k) { open_section(i); return; }
    s9_return(0);
}
void menu_goto_tab(int t) { compact = 0; picker = confirm = 0; adj = 0; sp = 0; enter(0); for (int i = 0; i < nsects; i++) for (int k = 0; k < sects[i].ntabs; k++) if (sects[i].tabs[k] == t) { open_section(i); return; } }
/* ---------------------------------------------------------------- activation */
/* ---- touch pass: picker sheet (chips for short lists, a scrolling list of big rows for long ones) and adjust sheet ---- */
#define SHEET_TOP_MIN 72
#define CHIP_H 72
#define OPT_H 84
static int risky(const item *it) { return it && (it->flags & FL_DANGER); }
static int pick_rows(void) { return picker ? (picker->nch + pick_cols - 1) / pick_cols : 0; }
static int sheet_h(void)
{
    if (adj) return 252;
    if (confirm) return 214;
    if (!picker) return 0;
    int extra = pick_pend >= 0 ? 96 : 0;
    if (pick_list) return SCR_H - SHEET_TOP_MIN;
    return 84 + pick_rows() * (CHIP_H + GAP) + 12 + extra;
}
static int pick_list_vis(void) { return SCR_H - SHEET_TOP_MIN - 84 - (pick_pend >= 0 ? 96 : 8); }
static int pick_list_max(void) { int m = picker->nch * OPT_H - pick_list_vis(); return m > 0 ? m : 0; }
static void pick_show(int k, int snap)
{
    if (!pick_list) return;
    int t = sh_scroll_to, top = k * OPT_H, vis = pick_list_vis();
    if (top < t) t = top; if (top + OPT_H > t + vis) t = top + OPT_H - vis;
    sh_scroll_to = clampi(t, 0, pick_list_max()); sh_fling = 0; if (snap) { sh_scroll.x = sh_scroll_to << 16; sh_scroll.v = 0; }
}
static int sheet_top_y(void)
{
    int s12 = sheet.x >> 4, e = ease_out(s12), h = sheet_h(), y = SCR_H - h * e / 4096;
    return y < SHEET_TOP_MIN ? SHEET_TOP_MIN : y;
}
static void open_picker(const item *it)
{
    picker = it; pick_sel = it->val ? clampi(*it->val, 0, it->nch - 1) : 0; pick_pend = -1;
    if (it->nch > 9) {
        /* > 3 rows even in 3 columns: skip measuring every choice string (avoids dozens of cold SD card tr() reads) */
        pick_cols = 1; pick_list = 1;
    } else {
        int mw = 0; for (int k = 0; k < it->nch; k++) { int w = g_textb_w(&F_MDB, it->choices[k], 0); if (w > mw) mw = w; }
        int cw3 = (SCR_W - 48 - 2 * GAP) / 3, cw2 = (SCR_W - 48 - GAP) / 2;
        pick_cols = mw + 64 <= cw3 ? 3 : mw + 64 <= cw2 ? 2 : 1;
        pick_chip_w = pick_cols == 3 ? cw3 : cw2;
        pick_list = pick_cols == 1 || pick_rows() > 3;
        if (pick_list) pick_cols = 1;
    }
    if (pick_list) { sh_scroll_to = 0; pick_show(pick_sel, 1); if (pick_sel > 1) { sh_scroll_to = clampi((pick_sel - 1) * OPT_H, 0, pick_list_max()); sh_scroll.x = sh_scroll_to << 16; } }
    sheet.x = Q16(1); sheet.v = 0;
    m_prewarm = 1;
}
static void pick_apply(int k)
{
    const item *it = picker; picker = 0; pick_pend = -1;
    if (it && it->val && k >= 0 && k < it->nch && *it->val != k) { *it->val = k; if (it->changed) it->changed(it); maybe_refresh_cond(it); }
}
static void lut_op_changed(const item *it) { (void)it; lp_idx = -2; if (cfg.lut) feat_apply_engine(); }
static const item lut_op_item = { "Opacity", IT_INT, 0, IC_LAYERS, &ui_lut_strength, 0, 0, 0, 100, 10, "%", lut_op_changed, 0, "0% = the base only (camera style, or plain V-Log L), 100% = the full LUT", 0 };
static int rep_mult = 1;
static void set_int(const item *it, int v)
{
    int st = it->step ? it->step : 1; v = clampi(v, it->min, it->max); v = it->min + (v - it->min + (v >= it->min ? st / 2 : 0)) / st * st; v = clampi(v, it->min, it->max);
    if (it->val && *it->val != v) { *it->val = v; if (it->changed) it->changed(it); }
}
static void open_adjust(const item *it) { adj = it; }
#define ADJ_TRACK_X 160
#define ADJ_TRACK_W 400
static void adj_from_x(int x)
{
    if (!adj || !adj->val) return; int r = adj->max - adj->min, k = clampi(x - ADJ_TRACK_X, 0, ADJ_TRACK_W);
    set_int(adj, adj->min + (r <= 4000000 ? k * r / ADJ_TRACK_W : r / ADJ_TRACK_W * k));
}
static void activate(const item *it, int from_touch_x)
{
    if (!it) return;
    if (it->flags & FL_RESEARCH) { menu_toast("Not available yet: still being researched", 1800); return; }
    switch (it->type) {
    case IT_TOGGLE: change(it, 1); break;
    case IT_CHOICE: if (it->nch <= 3 && from_touch_x < 0) change(it, 1); else open_picker(it); break;
    case IT_ACTION: if ((it->flags & FL_DANGER) || s_has(it->label, "restore default")) { confirm = it; conf_focus = 1; } else if (it->changed) { it->changed(it); maybe_refresh_cond(it); } break;
    case IT_SUB: if (it->sub) push(SC_PAGE, -1, it->sub); break;
    case IT_INT: if (from_touch_x >= 0 && it->val) { open_adjust(it); break; }
        if (from_touch_x < 0 && it->val) { int st = it->step ? it->step : 1; if (*it->val + st > it->max) { *it->val = it->min; if (it->changed) it->changed(it); } else change(it, 1); } break;
    default: break;
    }
}
static void lut_set(int idx) { feat_lut_select(idx < 0 ? 0 : idx + 1); lp_idx = -2; menu_toast(cfg.lut ? lut_name[cfg.lut - 1] : "Live LUT off", 1200); }
static void lut_activate(int r, int dx)
{
    switch (lr_kind[r]) {
    case LR_OFF: lut_set(-1); break;
    case LR_STRENGTH: { int o = ui_lut_strength; ui_lut_strength = clampi(ui_lut_strength + (dx ? dx : 1) * 10, 0, 100); if (!dx && o == 100) ui_lut_strength = 0; lp_idx = -2;
        if (ui_lut_strength != o && cfg.lut) feat_apply_engine(); break; }       /* the live table follows the strength */
    case LR_MODE: if (lut_mode_item) change(lut_mode_item, dx ? dx : 1); break;
    case LR_BASE: if (cfg.lut > 0 && feat_lut_is_card(cfg.lut - 1)) { feat_lut_set_base(cfg.lut - 1, !feat_lut_base(cfg.lut - 1)); lp_idx = -2; menu_toast(feat_lut_base(cfg.lut - 1) ? "Base V-Log L: the LUT gets V-Log input" : "Base camera style: on top of the Photo Style", 1600); }
                  else menu_toast("Built-in LUTs are Rec.709 LUTs: base camera style", 1600); break;
    case LR_LUT: lut_set(cfg.lut == lr_val[r] + 1 ? -1 : lr_val[r]); break;
    }
}
/* ---------------------------------------------------------------- keys */
static void hsl_switch_mode(int mode)
{
    const page *np = pages_hsl_page(mode);
    if (!np || stk[sp].pg == np) return;
    int keep_sel = L.sel, keep_scroll = L.scroll_to;
    stk[sp].pg = np;
    build_view(&stk[sp]);
    L.sel = clampi(keep_sel, 0, L.n ? L.n - 1 : 0);
    L.scroll_to = clampi(keep_scroll, 0, list_max_scroll());
    L.scroll.x = L.scroll_to << 16; L.scroll.v = 0;
    L.hl.x = L.y[L.sel] << 16; L.hl.v = 0;
    L.hlh.x = L.h[L.sel] << 16; L.hlh.v = 0;
    help_t0 = now; m_prewarm = 1;
}
static void hsl_zero_cur(void)
{
    if (!L.n || L.sel >= nvr) return;
    const item *it = vr[L.sel].it;
    if (!it || !it->val) return;
    if (*it->val != 0) { *it->val = 0; if (it->changed) it->changed(it); }
    menu_toast("Reset to 0", 900);
}
static void key_page(u32 k)
{
    const item *it = L.n ? vr[L.sel].it : 0;
    int hm = pages_is_hsl(stk[sp].pg);
    if (hm >= 0) {
        if (k & K_PLAY) { hsl_switch_mode((hm + 1) % 3); return; }
        if (k & K_AFAE) { hsl_zero_cur(); return; }
    }
    if (k & K_UP) list_move(-1, 1);
    if (k & K_DOWN || k & K_DIAL) list_move(1, 1);
    if (k & K_LEFT) { if (it && (it->type == IT_TOGGLE || it->type == IT_CHOICE || it->type == IT_INT)) { change(it, -1); maybe_refresh_cond(it); } else pop(); }
    if (k & K_RIGHT) { if (it && (it->type == IT_TOGGLE || it->type == IT_CHOICE || it->type == IT_INT)) { change(it, 1); maybe_refresh_cond(it); } else if (it && it->type == IT_SUB) activate(it, -1); }
    if (k & K_MENU) activate(it, -1);
}
static void lut_level_go(int lvl, int cat)          /* move within the Live LUT screen: 0 categories, 1 list, 2 settings */
{
    lut_level = lvl; if (lvl == 1) lut_cat = cat;
    build_lut();
    L.sel = 0; L.fling = 0; L.scroll.x = 0; L.scroll.v = 0; L.scroll_to = 0;
    if (lvl == 1) for (int i = 0; i < nlr; i++) if (lr_kind[i] == LR_LUT && lr_val[i] == cfg.lut - 1) { L.sel = i; break; }
    if (lvl == 0) for (int i = 0; i < nlr; i++) if (lr_kind[i] == LR_CAT && lr_val[i] == (short)cat) { L.sel = i; break; }
    int g = 0; if (nlr) while (!list_ok(L.sel) && g++ < nlr) L.sel = (L.sel + 1) % nlr;
    if (nlr) list_show(L.sel, 1);
    help_t0 = now;
}
static void lut_open_cat(int cat) { lut_level_go(1, cat); }
static void lut_open_set(void) { lut_set_from = lut_level; lut_level_go(2, lut_cat); }
static void lut_back(void) { if (lut_level == 2 && lut_set_from == 1) { lut_level_go(1, lut_cat); return; } int cat = lut_level == 1 ? lut_cat : -3; lut_level_go(0, cat); }
static void menu_back(void) { if (stk[sp].scr == SC_LUT && lut_level > 0) { lut_back(); go_transition(); return; } pop(); }
/* favourite / unfavourite the highlighted LUT (shared by the AF/AE key and the on-screen Fav button) */
static void lut_fav_toggle(void)
{
    if (!(L.n && L.sel < nlr && lr_kind[L.sel] == LR_LUT)) return;
    int li = lr_val[L.sel]; fav_lut_toggle(li);
    menu_toast(fav_lut(li) ? "Added to favourites" : "Removed from favourites", 1200);
    if (lut_cat == -2) { build_lut(); if (nlr <= 1) lut_back(); else { L.sel = clampi(L.sel, 1, nlr - 1); list_show(L.sel, 1); } }
}
static void key_lut(u32 k)
{
    int r = L.sel;
    if (lut_level == 0) {                                           /* category page */
        if (k & K_UP) list_move(-1, 1);
        if (k & K_DOWN || k & K_DIAL) list_move(1, 1);
        if (k & (K_MENU | K_RIGHT)) { if (lr_kind[r] == LR_CAT) lut_open_cat(lr_val[r]); else if (lr_kind[r] == LR_CATSET) lut_open_set(); }
        return;
    }
    if (lut_level == 2) {                                           /* settings: Off / Opacity / Base / Mode */
        if (k & K_UP) list_move(-1, 1);
        if (k & K_DOWN || k & K_DIAL) list_move(1, 1);
        if (k & (K_LEFT | K_RIGHT)) lut_activate(r, k & K_LEFT ? -1 : 1);
        if (k & K_MENU) lut_activate(r, 0);
        return;
    }
    /* level 1: a category's LUT list */
    if (k & K_UP) list_move(-1, 1);
    if (k & K_DOWN || k & K_DIAL) list_move(1, 1);
    if (k & K_LEFT) { lut_back(); go_transition(); return; }
    if (k & (K_MENU | K_RIGHT)) { if (lr_kind[r] == LR_LUT) lut_activate(r, 0); }
    if (k & K_PLAY) { lut_open_set(); go_transition(); return; }
    if ((k & K_AFAE) && lr_kind[r] == LR_LUT) lut_fav_toggle();       /* AF/AE lock (plus the on-screen Fav button) */
}
static void shelf_step(int d) { int t = sh_target + d; if (t < 0) { sh_nudge = -1; return; } if (t >= sh_n) { sh_nudge = 1; return; } sh_target = t; }
static void shelf_load(void)
{
    if (!sh_n) return; int f = sh_list[sh_target];
    if (f == cfg.look && f) { load_film(0, 0); menu_toast("Film unloaded: camera style", 1500); return; }
    load_film(f, 1); sh_loading = 1; sh_load_t0 = now; sh_pos.x = sh_target << 16; sh_pos.v = 0;
}
static void shelf_fav_toggle(void)
{
    if (!sh_n) return;
    int f = sh_list[sh_target];
    if (f < 0) return;
    fav_film_toggle(f);
    int on = fav_film(f);
    menu_toast(on ? "Added to favourites" : "Removed from favourites", 1200);
    if (sh_group == SH_FAVOR) {                    /* the Favourites shelf shrank or lost this film: rebuild it */
        int at = shelf_fill(SH_FAVOR, f);
        if (sh_n == 0) { sh_target = 0; shelf_switch(1); }
        else { sh_target = clampi(at, 0, sh_n - 1); sh_pos.x = sh_target << 16; sh_pos.v = 0; }
    }
}
static void key_shelf(u32 k)
{
    if (sh_loading) return;
    if (k & K_LEFT) shelf_step(-1);
    if (k & (K_RIGHT | K_DIAL)) shelf_step(1);
    if (k & K_UP) shelf_switch(-1);
    if (k & K_DOWN) shelf_switch(1);
    if (k & K_MENU) shelf_load();
    if (k & K_PLAY) { if (sh_n) { dt_film = sh_list[sh_target]; push(SC_DETAIL, -1, 0); } }
    if (k & K_AFAE) shelf_fav_toggle();
}
static void detail_step(int d)
{
    int i = 0; while (i < sh_n && sh_list[i] != dt_film) i++;
    i += d; if (i < 0 || i >= sh_n) return; dt_film = sh_list[i]; sh_target = i; sh_pos.x = i << 16; dt_spin.x = (d > 0 ? Q16(1) : -Q16(1)) / 6; dt_spin.v = 0;
}
static void detail_fav_toggle(void)
{
    if (dt_film < 0) return;
    fav_film_toggle(dt_film);
    menu_toast(fav_film(dt_film) ? "Added to favourites" : "Removed from favourites", 1200);
}
static void key_detail(u32 k)
{
    if (k & K_LEFT) detail_step(-1);
    if (k & (K_RIGHT | K_DIAL)) detail_step(1);
    if (k & (K_UP | K_DOWN)) dt_focus = !dt_focus;
    if (k & K_AFAE) detail_fav_toggle();
    if (k & K_MENU) { if (dt_focus) push(SC_PAGE, SECT_FINETUNE, 0); else if (dt_film == cfg.look && dt_film) { load_film(0, 0); menu_toast("Film unloaded: camera style", 1500); } else { load_film(dt_film, 1); menu_toast("Loaded", 1200); } }
}
/* home (touch pass): the film card (with its Fine-tune button) and a grid of tiles: 3+3+2 for 8 tiles, else 3 across then rows of 2 */
static void tile_rect(int i, int *x, int *y, int *w, int *h)          /* i: section 1..nsects-1 */
{
    int n = nsects - 1, k = i - 1, r, c, cols, rows;
    if (n == 8) {
        rows = 3;
        if (k < 3) { r = 0; c = k; cols = 3; }
        else if (k < 6) { r = 1; c = k - 3; cols = 3; }
        else { r = 2; c = k - 6; cols = 2; }
    } else {
        int first = n < 3 ? n : 3;
        rows = 1 + (n - first + 1) / 2;
        if (k < first) { r = 0; c = k; cols = first; }
        else { r = 1 + (k - first) / 2; c = (k - first) % 2; cols = (r == rows - 1 && (n - first) % 2) ? 1 : 2; }
    }
    int th = (HOME_BOT - LIST_Y - (rows - 1) * GAP) / rows;
    *w = (HG_W - (cols - 1) * GAP) / cols; *x = HG_X + c * (*w + GAP); *y = LIST_Y + r * (th + GAP); *h = th;
}
#define FT_H 96                                       /* the card's Fine-tune button zone */
static void home_rect(int c, int *x, int *y, int *w, int *h)
{
    if (c < 0) { *x = HC_X; *y = HC_Y + HC_H - FT_H; *w = HC_W; *h = FT_H; return; }
    if (c == 0) { *x = HC_X; *y = HC_Y; *w = HC_W; *h = HC_H - FT_H; return; }
    tile_rect(c, x, y, w, h);
}
/* arrow keys on the home grid: the nearest element in that direction; one that overlaps the current one across the
 * direction of travel wins over one that does not (the card's right neighbour is the first tile of its row) */
static void home_move(int dx, int dy)
{
    int cur = home_ft ? -1 : L.sel, best = -99, bd = 1 << 30, ax, ay, aw, ah; home_rect(cur, &ax, &ay, &aw, &ah);
    for (int c = -1; c < nsects; c++) { if (c == cur) continue; int bx, by, bw, bh; home_rect(c, &bx, &by, &bw, &bh);
        int along = dx ? (dx > 0 ? bx - (ax + aw) : ax - (bx + bw)) : (dy > 0 ? by - (ay + ah) : ay - (by + bh)); if (along < -4) continue;
        int ov = dx ? (by < ay + ah && by + bh > ay) : (bx < ax + aw && bx + bw > ax);
        int across = ov ? 0 : dx ? ABS((by + bh / 2) - (ay + ah / 2)) : ABS((bx + bw / 2) - (ax + aw / 2));
        int d = along * 4 + across * 2 + (ov ? (dx ? by : bx) / 8 : 0); if (d < bd) { bd = d; best = c; } }
    if (best != -99) { home_ft = best < 0; if (best >= 0) L.sel = best; help_t0 = now; }
}
static void key_home(u32 k)
{
    if (k & K_UP) home_move(0, -1);
    if (k & K_DOWN) home_move(0, 1);
    if (k & K_LEFT) home_move(-1, 0);
    if (k & K_RIGHT) home_move(1, 0);
    if (k & K_DIAL) { if (home_ft) { home_ft = 0; L.sel = 1 % nsects; } else if (L.sel == 0) home_ft = 1; else L.sel = (L.sel + 1) % nsects; }
    if (k & K_MENU) { if (home_ft) push(SC_PAGE, SECT_FINETUNE, 0); else open_section(L.sel); }
    if (k & K_AFAE) {
        int r = feat_looks_toggle(1);
        if (r >= 0) { lp_idx = -2; menu_toast(r ? "Film & LUT restored" : "Film & LUT unloaded", 1400); }
        else menu_toast("No film or LUT loaded", 1200);
    }
}
static void key_picker(u32 k)
{
    const item *it = picker; int n = it->nch, c = pick_list ? 1 : pick_cols;
    if (k & K_UP) pick_sel = pick_sel - c >= 0 ? pick_sel - c : pick_list ? n - 1 : pick_sel;
    if (k & K_DOWN) pick_sel = pick_sel + c < n ? pick_sel + c : pick_list ? 0 : pick_sel;
    if (k & K_DIAL) pick_sel = (pick_sel + 1) % n;
    if (!pick_list && (k & K_LEFT)) pick_sel = (pick_sel + n - 1) % n;
    if (!pick_list && (k & K_RIGHT)) pick_sel = (pick_sel + 1) % n;
    if (k & (K_UP | K_DOWN | K_DIAL | K_LEFT | K_RIGHT)) { if (pick_pend >= 0) pick_pend = pick_sel; pick_show(pick_sel, 0); }
    if ((k & K_MENU) || (pick_list && (k & K_RIGHT))) { if (risky(it) && pick_pend != pick_sel) pick_pend = pick_sel; else pick_apply(pick_sel); return; }
    if (k & (K_FN2 | K_HALF) || (pick_list && (k & K_LEFT))) { picker = 0; pick_pend = -1; }
}
static void key_adjust(u32 k)
{
    if (k & (K_LEFT | K_DOWN)) change(adj, -1);
    if (k & (K_RIGHT | K_UP | K_DIAL)) change(adj, 1);
    if (k & (K_MENU | K_FN2 | K_HALF)) adj = 0;
}
static void peek_enter(void)
{
    peek_saved_look = cfg.look; peek_saved_lut = cfg.lut; peek_active = 1; compact = 1;
    int s = stk[sp].scr;
    if (s == SC_SHELF && sh_n) load_film(sh_list[sh_target], 0);
    else if (s == SC_LUT && L.n) { if (lr_kind[L.sel] == LR_LUT) { feat_lut_select(lr_val[L.sel] + 1); lp_idx = -2; } else if (lr_kind[L.sel] == LR_OFF) { feat_lut_select(0); lp_idx = -2; } }
}
static void peek_exit(void)
{
    compact = 0;
    if (!peek_active) return;
    peek_active = 0;
    if (cfg.look != peek_saved_look) { cfg.look = peek_saved_look; feat_look_defer(); }
    if (cfg.lut != peek_saved_lut) { feat_lut_select(peek_saved_lut); lp_idx = -2; }
}
static int peek_film_step(int d) { shelf_step(d); if (sh_n) { load_film(sh_list[sh_target], 0); } return 1; }
static void key_peek(u32 k)
{
    int s = stk[sp].scr;
    if (k & (K_DISP | K_FN2)) { peek_exit(); return; }
    if (k & K_MENU) {
        if (s == SC_SHELF) { peek_active = 0; compact = 0; if (sh_n) { int f = sh_list[sh_target]; load_film(f, 1); menu_toast(f ? film_name(f) : "Camera style", 1200); } return; }
        if (s == SC_LUT) { peek_active = 0; compact = 0; if (L.n) { if (lr_kind[L.sel] == LR_LUT) lut_set(lr_val[L.sel]); else if (lr_kind[L.sel] == LR_OFF) lut_set(-1); } return; }
        peek_exit(); return;
    }
    if (s == SC_SHELF) { if (k & K_LEFT) peek_film_step(-1); if (k & (K_RIGHT | K_DIAL)) peek_film_step(1); return; }
    if (s == SC_LUT) { int d = k & K_LEFT ? -1 : k & (K_RIGHT | K_DIAL) ? 1 : 0; if (d) { list_move(d, 0); if (lr_kind[L.sel] == LR_LUT) { feat_lut_select(lr_val[L.sel] + 1); lp_idx = -2; } else if (lr_kind[L.sel] == LR_OFF) { feat_lut_select(0); lp_idx = -2; } } return; }
    if (s == SC_PAGE) { const item *it = vr[L.sel].it; if (k & K_UP) list_move(-1, 1); if (k & K_DOWN) list_move(1, 1); if (k & K_LEFT) change(it, -1); if (k & (K_RIGHT | K_DIAL)) change(it, 1); }
}
void menu_key(u32 k, u32 held)
{
    (void)held;
    if (!g_open && s9_is_open()) { s9_key(k, held); return; }   /* S9: */
    if (!g_open) return;
    if (k) touch_mode = 0;                                           /* the hints follow the input used last */
    if (k & K_HALF) { menu_close(); return; }
    if (stk[sp].scr == SC_APP) { if ((k & K_FN2) || (app_key && !app_key(k))) pop(); return; }
    if (confirm) { if (k & (K_UP | K_DOWN | K_RIGHT | K_DIAL)) conf_focus = !conf_focus;
        if (k & K_MENU) { const item *it = confirm; confirm = 0; if (conf_focus && it->changed) it->changed(it); } else if (k & (K_FN2 | K_LEFT)) confirm = 0; return; }
    if (adj) { key_adjust(k); return; }
    if (picker) { key_picker(k); return; }
    if (compact) { key_peek(k); return; }
    if (k & K_DISP) { peek_enter(); return; }
    if (k & K_FN2) { menu_back(); return; }
    switch (stk[sp].scr) {
    case SC_HOME: key_home(k); break;
    case SC_PAGE: key_page(k); break;
    case SC_LUT: key_lut(k); break;
    case SC_SHELF: key_shelf(k); break;
    case SC_DETAIL: key_detail(k); break;
    }
}
/* ---------------------------------------------------------------- LUT preview: a colour chart through the LUT */
static const u8 CHART[24][3] = { {115,82,68},{194,150,130},{98,122,157},{87,108,67},{133,128,177},{103,189,170},{214,126,44},{80,91,166},{193,90,99},{94,60,108},{157,188,64},{224,163,46},
    {56,61,150},{70,148,73},{175,54,60},{231,199,31},{187,86,149},{8,133,161},{243,243,242},{200,200,200},{160,160,160},{122,122,121},{85,85,85},{52,52,52} };
static u8 lp_tab[2187] FAR;
/* RGB -> BT.601 full-range YCbCr -> the 9x9x9 table exactly as the camera applies it (lutc.c) -> RGB */
static u32 lut_rgb(const u8 *t, int R, int G, int B, int s)
{
    int y = (19595 * R + 38470 * G + 7471 * B + 32768) >> 16, cb = 128 + ((-11059 * R - 21709 * G + 32768 * B) >> 16), cr = 128 + ((32768 * R - 27439 * G - 5329 * B) >> 16);
    y = clampi(y, 0, 255); cb = clampi(cb, 0, 255); cr = clampi(cr, 0, 255);
    int Y, Cb, Cr; lut9_apply_ycc(t, y, cb, cr, &Y, &Cb, &Cr); Cb -= 128; Cr -= 128;
    int r = clampi(Y + ((91881 * Cr) >> 16), 0, 255), g = clampi(Y - ((22554 * Cb + 46802 * Cr) >> 16), 0, 255), b = clampi(Y + ((116130 * Cb) >> 16), 0, 255);
    r = R + (r - R) * s / 100; g = G + (g - G) * s / 100; b = B + (b - B) * s / 100;
    return RGB(r, g, b);
}
/* film detail (build 2): the film's own table, read from NOVALUTS.BIN 220 ms after the film shown settles; the tone
 * curve and the colour chart on the detail screen are computed from it (what the camera will do) */
static u8 dt_tab[2187] FAR; static int dt_tab_key = -1, dt_tab_want = -1, dt_tab_ok; static u32 dt_tab_t;
static u32 dt_orig[24], dt_patch[24];
static int dt_var(int f) { return f == cfg.look ? cfg.film_var : 0; }
static int dt_strength(int f) { return f == cfg.look ? cfg.look_strength : 100; }
static void detail_preview_tick(void)
{
    int f = stk[sp].scr == SC_DETAIL && feat_film_is_lut(dt_film) ? dt_film : -1, key = f < 0 ? -1 : f * 8 + dt_var(f);
    if (key != dt_tab_want) { dt_tab_want = key; dt_tab_t = now; }
    if (key < 0 || key == dt_tab_key || now - dt_tab_t < 220 || tc.drag) return;
    dt_tab_key = key; dt_tab_ok = feat_film_table(f, dt_var(f), dt_tab);
    for (int i = 0; i < 24; i++) { dt_orig[i] = RGB(CHART[i][0], CHART[i][1], CHART[i][2]); dt_patch[i] = dt_tab_ok ? lut_rgb(dt_tab, CHART[i][0], CHART[i][1], CHART[i][2], dt_strength(f)) : dt_orig[i]; }
    extern int dt_curve_film; dt_curve_film = -1;                                            /* recompute the curve from the table */
}
static void lut_preview_tick(void)
{
    int r = stk[sp].scr == SC_LUT && L.n ? L.sel : -1, want = r >= 0 && lr_kind[r] == LR_LUT ? lr_val[r] : cfg.lut - 1;
    if (want != lp_want) { lp_want = want; lp_t = now; }
    if (want == lp_idx || now - lp_t < 220 || tc.drag || stk[sp].scr != SC_LUT) return;     /* the card is read only on the Live LUT screen */
    lp_idx = want; int vb = want >= 0 ? feat_lut_preview(want, lp_tab) : -1; lp_ok = vb >= 0;   /* the composed table at the current opacity */
    const u8 *pm = vb == 1 ? feat_vlog_preview() : 0;                                            /* V-Log base: the chart goes through the V-Log curve first */
#define PM(v) (pm ? pm[v] : (v))
    for (int i = 0; i < 24; i++) { lp_orig[i] = RGB(CHART[i][0], CHART[i][1], CHART[i][2]); lp_patch[i] = lp_ok ? lut_rgb(lp_tab, PM(CHART[i][0]), PM(CHART[i][1]), PM(CHART[i][2]), 100) : lp_orig[i]; }
    for (int i = 0; i < 11; i++) { int v = i * 255 / 10; lp_wedge[i] = lp_ok ? lut_rgb(lp_tab, PM(v), PM(v), PM(v), 100) : RGB(v, v, v); }
#undef PM
}
/* ---------------------------------------------------------------- touch (touch pass, night 4)
 * Every screen registers its targets while it draws (ui_hit, first band of the frame), so what is on screen is exactly
 * what can be hit. Press: the target under the finger (or the nearest within TOUCH_SLOP) shows its pressed state.
 * Release on the same target = tap; moving more than DRAG_TH px turns the touch into a drag: vertical in a list scrolls
 * (momentum, rubber band), horizontal on a number row scrubs the value, from the left edge goes back, elsewhere on a section
 * page switches section; a release off the target cancels. Steppers repeat while held (380 ms, then faster). */
#define HT(t, i) ((t) << 12 | ((i) & 0xfff))
enum { T_ROW = 1, T_TILE, T_CARD, T_FT, T_OPT, T_OK, T_CANCEL, T_DONE, T_SCRIM, T_MINUS, T_PLUS, T_SLIDE, T_SHTAB, T_CAN, T_INFO, T_DTBTN, T_DTNAV, T_PEEK, T_FAV, T_HSLTAB, T_HSLZERO, T_LUTSET };
static int section_page(void) { const frame *f = &stk[sp]; return f->scr == SC_PAGE && !f->pg && f->sect >= 0 && f->sect < nsects && !s9_ret; }
static int section_next(int d) { for (int i = stk[sp].sect + d; i >= 0 && i < nsects; i += d) if (sects[i].kind == SK_PAGES) return i; return -1; }
static void section_step(int d)
{
    int i = section_next(d); if (i < 0) { menu_toast(d > 0 ? "Last section" : "First section", 700); return; }
    if (sp > 0 && stk[sp - 1].scr == SC_HOME) stk[sp - 1].sel = i;
    stk[sp].sect = i; stk[sp].sel = 0; stk[sp].scroll = 0; enter(1); go_transition();
}
static int in_list(int x, int y) { return y >= L.top && y < L.top + L.vis && x >= L.x && x < L.x + L.w; }
static int pressed_id(void)
{
    if (!tc.down || tc.id < 0 || tc.mode == M_SLIDER || (tc.drag && tc.mode != M_NONE)) return -1;
    return !tc.drag || ui_hit_find(tc.x, tc.y, TOUCH_SLOP, 0) == tc.id ? tc.id : -1;
}
static int scrub_value(const item *it, int sval, int dx)
{
    if (!is_wide_int(it)) return sval + dx * (it->max - it->min) / 300;
    int st = it->step ? it->step : 1, n = dx / 8; n += n * ABS(dx) / 120; return sval + n * st;
}
static int ui_sig(void) { return stk[sp].scr | sp << 4 | (picker != 0) << 8 | (confirm != 0) << 9 | (adj != 0) << 10 | compact << 11 | (int)(stk[sp].sect & 0xff) << 12; }
static void fire(int id, int x, int y)
{
    int t = id >> 12, i = id & 0xfff, s = stk[sp].scr, sig = ui_sig();
    if (id == UI_BACK) { if (stk[sp].scr == SC_LUT && lut_level > 0) menu_back(); else if (sp > 0 || s9_ret) pop(); }
    else if (id == UI_PEEK) peek_enter();
    else if (id == UI_CLOSE) { menu_close(); return; }
    else switch (t) {
    case T_ROW:
        if (s == SC_PAGE && i < nvr) { const item *it = vr[i].it; L.sel = i; help_t0 = now; activate(it, x); }
        else if (s == SC_LUT && i < nlr) { L.sel = i; help_t0 = now;
            if (lut_level == 0) { if (lr_kind[i] == LR_CAT) lut_open_cat(lr_val[i]); else if (lr_kind[i] == LR_CATSET) lut_open_set(); }
            else if (lut_level == 2) { if (lr_kind[i] == LR_STRENGTH) open_adjust(&lut_op_item); else if (lr_kind[i] == LR_MODE && lut_mode_item) open_picker(lut_mode_item); else lut_activate(i, lr_kind[i] == LR_BASE ? 1 : 0); }
            else if (lr_kind[i] == LR_LUT) lut_activate(i, 0); }
        break;
    case T_TILE: L.sel = i; home_ft = 0; open_section(i); break;
    case T_CARD: L.sel = 0; home_ft = 0; open_section(0); break;
    case T_FT: home_ft = s == SC_HOME; push(SC_PAGE, SECT_FINETUNE, 0); break;
    case T_OPT: if (picker) { pick_sel = i; if (risky(picker)) pick_pend = i; else pick_apply(i); } break;
    case T_OK: if (confirm) { const item *it = confirm; confirm = 0; if (it->changed) it->changed(it); } else if (picker && pick_pend >= 0) pick_apply(pick_pend); break;
    case T_CANCEL: confirm = 0; picker = 0; pick_pend = -1; break;
    case T_DONE: case T_SCRIM: if (t == T_SCRIM && i) break; adj = 0; picker = 0; confirm = 0; pick_pend = -1; break;
    case T_MINUS: case T_PLUS: if (adj) { int st = adj->step ? adj->step : 1; set_int(adj, *adj->val + (t == T_PLUS ? 1 : -1) * st * rep_mult); } break;
    case T_SHTAB: if (i != sh_group && shelf_visible(i)) { int g = 0; while (sh_group != i && g++ < SH_COUNT) shelf_switch(i > sh_group ? 1 : -1); } break;
    case T_CAN: if (!sh_loading) { int d = i - 8; if (!d) shelf_load(); else sh_target = clampi(sh_target + d, 0, sh_n - 1); } break;
    case T_INFO: if (sh_n && !sh_loading) { dt_film = sh_list[sh_target]; push(SC_DETAIL, -1, 0); } break;
    case T_DTBTN: dt_focus = i; key_detail(K_MENU); break;
    case T_DTNAV: detail_step(i ? 1 : -1); break;
    case T_PEEK: if (i == 3) peek_enter(); else if (i == 0) key_peek(K_LEFT); else if (i == 1) key_peek(K_RIGHT); else peek_exit(); break;
    case T_FAV: if (s == SC_SHELF) shelf_fav_toggle(); else if (s == SC_LUT) lut_fav_toggle(); else if (s == SC_DETAIL) detail_fav_toggle(); break;
    case T_HSLTAB: if (s == SC_PAGE) hsl_switch_mode(i); break;
    case T_HSLZERO: if (s == SC_PAGE) hsl_zero_cur(); break;
    case T_LUTSET: if (s == SC_LUT) { lut_open_set(); go_transition(); } break;
    }
    if (ui_sig() != sig) { tap_t = now; tap_x = x; tap_y = y; }
}
static int drag_mode(void)
{
    int s = stk[sp].scr;
    if (compact) return tc.axis == 1 ? M_SWIPE : M_NONE;
    if (picker && pick_list && tc.axis == 2 && tc.y0 >= SHEET_TOP_MIN + 84) return M_SHEET;
    if (picker || confirm || adj) return M_NONE;
    if (tc.axis == 1 && tc.x0 < EDGE_W && (sp > 0 || s9_ret)) return M_EDGE;
    if ((s == SC_PAGE || s == SC_LUT) && in_list(tc.x0, tc.y0)) {
        if (tc.axis == 2) return M_SCROLL;
        if (tc.kind & HK_SCRUB) return M_SCRUB;
        if (s == SC_PAGE && section_page()) return M_SWIPE;
        return M_NONE; }
    if (s == SC_PAGE && tc.axis == 1 && section_page()) return M_SWIPE;
    if (s == SC_SHELF && !sh_loading && tc.y0 > TABS_Y + 36 && tc.y0 < FLOOR_Y + 30) return tc.axis == 1 ? M_SHELF : M_SHELFV;
    if (s == SC_DETAIL && tc.axis == 1) return M_SWIPE;
    return M_NONE;
}
static const item *scrub_item(void)
{
    int r = tc.id & 0xfff, s = stk[sp].scr;
    if (s == SC_PAGE && r < nvr && vr[r].it->type == IT_INT && vr[r].it->val) return vr[r].it;
    if (s == SC_LUT && r < nlr && lr_kind[r] == LR_STRENGTH) return &lut_op_item;
    return 0;
}
int menu_touch_on = 1;
void menu_touch(int x, int y, int state)
{
    if (!menu_touch_on) { tc.down = 0; return; }                     /* switched off: taps are swallowed (fw.c keeps them from the camera) */
    if (!g_open && s9_is_open()) { s9_touch(x, y, state); return; }   /* S9: */
    if (!g_open) return;
    u32 t = p_ticks();
    if (state == 1) {
        touch_mode = 1;
        if (tap_x >= 0 && now - tap_t < 300 && ABS(x - tap_x) < 50 && ABS(y - tap_y) < 50) { tc.down = 0; return; }   /* the second of two quick taps after a screen change */
        tc.down = 1; tc.drag = 0; tc.axis = 0; tc.x0 = tc.lx = tc.x = x; tc.y0 = tc.ly = tc.y = y; tc.t0 = tc.lt = t; tc.tn = now; tc.next = now + 380;
        tc.vel = 0; tc.mode = M_NONE; tc.repeated = 0; tc.nrep = 0; tc.kind = 0;
        tc.id = ui_hit_find(x, y, TOUCH_SLOP, &tc.kind);
        if ((L.fling > 300 || L.fling < -300) && in_list(x, y)) tc.id = -1;   /* a touch that catches a moving list only stops it */
        L.fling = 0; if (sh_fling > 300 || sh_fling < -300) tc.id = -1; sh_fling = 0;
        if (tc.kind & HK_SLIDER) { tc.mode = M_SLIDER; adj_from_x(x); }
        return; }
    if (!tc.down) return;
    if (state == 3) {
        int dx = x - tc.x0, dy = y - tc.y0;
        if (!tc.drag && (ABS(dx) > DRAG_TH || ABS(dy) > DRAG_TH)) {
            tc.drag = 1; tc.axis = ABS(dx) > ABS(dy) ? 1 : 2;
            if (tc.mode != M_SLIDER) tc.mode = drag_mode();
            if (tc.mode == M_SCROLL) tc.start = L.scroll.x >> 16;
            if (tc.mode == M_SHEET) tc.start = sh_scroll.x >> 16;
            if (tc.mode == M_SHELF) tc.start = sh_pos.x;
            if (tc.mode == M_SCRUB) { const item *it = scrub_item(); if (it) { tc.sval = *it->val; L.sel = tc.id & 0xfff; help_t0 = now; } else tc.mode = M_NONE; }
        }
        if (tc.drag) {
            int dtm = (int)(t - tc.lt); if (dtm > 0) { int v = ((tc.axis == 1 ? x - tc.lx : y - tc.ly) * 1000) / dtm; tc.vel = (tc.vel + v) / 2; }
            if (tc.mode == M_SCROLL) { int sc = tc.start - dy, m = list_max_scroll(); if (sc < 0) sc /= 3; if (sc > m) sc = m + (sc - m) / 3; L.scroll.x = sc << 16; L.scroll.v = 0; L.scroll_to = clampi(sc, 0, m); }
            if (tc.mode == M_SHEET) { int sc = tc.start - dy, m = pick_list_max(); if (sc < 0) sc /= 3; if (sc > m) sc = m + (sc - m) / 3; sh_scroll.x = sc << 16; sh_scroll.v = 0; sh_scroll_to = clampi(sc, 0, m); }
            if (tc.mode == M_SHELF) { int p = tc.start - dx * 65536 / 150; sh_pos.x = clampi(p, -Q16(1) / 3, ((sh_n - 1) << 16) + Q16(1) / 3); sh_pos.v = 0; sh_target = clampi((sh_pos.x + 32768) >> 16, 0, sh_n - 1); }
            if (tc.mode == M_SCRUB) { const item *it = scrub_item(); if (it) set_int(it, scrub_value(it, tc.sval, dx)); }
        }
        if (tc.mode == M_SLIDER) adj_from_x(x);
        tc.lx = x; tc.ly = y; tc.lt = t; tc.x = x; tc.y = y; return; }
    if (state != 2) return;
    tc.down = 0; tc.x = x; tc.y = y;
    int dx = x - tc.x0, dy = y - tc.y0, v = tc.vel > 4000 ? 4000 : tc.vel < -4000 ? -4000 : tc.vel;
    if (tc.mode == M_SLIDER || tc.repeated) return;
    if (!tc.drag || tc.mode == M_NONE) { if (tc.id >= 0 && ui_hit_find(x, y, TOUCH_SLOP, 0) == tc.id) fire(tc.id, x, y); return; }
    switch (tc.mode) {
    case M_SCROLL: if (v > 150 || v < -150) L.fling = -v; else L.scroll_to = clampi(L.scroll.x >> 16, 0, list_max_scroll()); break;
    case M_SHEET: if (v > 150 || v < -150) sh_fling = -v; else sh_scroll_to = clampi(sh_scroll.x >> 16, 0, pick_list_max()); break;
    case M_SHELF: { int p = sh_pos.x - v * 65536 / 150 * 22 / 100; sh_target = clampi((p + 32768) >> 16, 0, sh_n - 1); } break;
    case M_SHELFV: if (dy < -50 || dy > 50) shelf_switch(dy < 0 ? 1 : -1); break;
    case M_EDGE: if (dx > 70) { if (stk[sp].scr == SC_LUT && lut_level > 0) menu_back(); else pop(); tap_t = now; tap_x = x; tap_y = y; } break;
    case M_SWIPE:
        if (compact) { if (dx < -50 || dx > 50) key_peek(dx < 0 ? K_RIGHT : K_LEFT); }
        else if (stk[sp].scr == SC_DETAIL) { if (dx < -50 || dx > 50) detail_step(dx < 0 ? 1 : -1); }
        else if (dx < -90 || dx > 90) section_step(dx < 0 ? 1 : -1);
        break;
    default: break;
    }
}
/* ---------------------------------------------------------------- tick */
static int iris_on(void) { return now - opened_at < 140; }
static void pose_of(int d, can_pose *p, int lift, int spread)
{
    int ad = ABS(d), n = ad > 65536 ? 65536 : ad, f = clampi(ad - 65536, 0, Q16(18) / 10), sx = d < 0 ? -1 : 1;
    p->cx8 = 360 * 256 + sx * (int)((((long long)n * 192 + (long long)f * 122) >> 8) * spread >> 8);
    p->scale = 256 - (n * 69 >> 16) - (f * 44 >> 16);
    p->light = clampi(256 - (n * 108 >> 16) - (f * 77 >> 16), 0, 256);
    p->rot = (int)(((long long)d * 5571) >> 16);
    p->floor_y = FLOOR_Y - (n * 12 >> 16) - (f * 8 >> 16) - lift;
    p->leader = 256; p->fast = (ABS(sh_pos.v) > Q16(2) / 10) || (sh_pos.x != (sh_target << 16));
    p->reflect = clampi(Q16(125) / 100 - ad, 0, 65536) * 64 >> 16;
}
void menu_tick(u32 now_ms)
{
    int dt = (int)(now_ms - last_tick); if (dt < 0 || dt > 60) dt = 33; last_tick = now_ms; now = now_ms;
    s9_tick(now_ms);                                                          /* S9: */
    if (T.accent != accent_set) { accent_src = T.accent; ui_theme(accent_src); accent_set = T.accent = C_ACCENT; T.accent_text = ui_gray(14); T.text = C_TEXT; T.dim = C_TEXT3; T.line = C_LINE; T.row = C_CARD; T.row_sel = C_ROW; }
    if (!g_open) return;
    if (toast_pending) { menu_toast(toast_pending, 1500); toast_pending = 0; }
    int s = stk[sp].scr;
    if (s == SC_HOME || s == SC_PAGE || s == SC_LUT) list_tick(dt);
    if (s == SC_PAGE) for (int i = 0; i < nvr; i++) { const item *it = vr[i].it;
        if (it->type == IT_TOGGLE) spring_step(&knob[i], it->val && *it->val ? Q16(1) : 0, dt, 520, 95);
        else if (it->type == IT_INT && it->val && !is_wide_int(it)) { knob[i].x = knob_of(it); knob[i].v = 0; } }
    if (picker || confirm || adj) spring_step(&sheet, Q16(1), dt, 300, 95);
    else { sheet.x = 0; sheet.v = 0; }
    if (picker && pick_list) { if (sh_fling && !(tc.down && tc.mode == M_SHEET)) fling_step(&sh_scroll, &sh_fling, &sh_scroll_to, pick_list_max(), dt);
                               else if (!(tc.down && tc.mode == M_SHEET)) spring_step(&sh_scroll, sh_scroll_to << 16, dt, 300, 95); }
    if (tc.down && !tc.drag && (tc.kind & HK_REPEAT) && tc.id >= 0 && (int)(now - tc.next) >= 0) {      /* press and hold: auto-repeat, faster and faster */
        rep_mult = tc.nrep >= 24 && adj && is_wide_int(adj) ? 10 : 1;
        fire(tc.id, tc.x, tc.y); rep_mult = 1; tc.repeated = 1; tc.nrep++; tc.next = now + (tc.nrep < 5 ? 120 : tc.nrep < 16 ? 70 : 40);
    }
    can_frame();
    if (s == SC_HOME) { spring_step(&home_spin, 0, dt, 90, 70); if (cfg.look) can_want(cfg.look); }
    if (s == SC_SHELF) {
        int goal = (sh_target << 16) + sh_nudge * Q16(18) / 100;
        if (!(tc.down && tc.drag && tc.mode == 2)) spring_step(&sh_pos, goal, dt, 420, 95);
        if (sh_nudge && ABS(sh_pos.x - goal) < Q16(5) / 100) sh_nudge = 0;
        spring_step(&sh_drop, 0, dt, 260, 90);
        if (sh_loading && now - sh_load_t0 > 1150) sh_loading = 0;
        int c = clampi((sh_pos.x + 32768) >> 16, 0, sh_n - 1);
        for (int d = 0; d <= 2 && sh_n; d++) { if (c + d < sh_n) can_want(sh_list[c + d]); if (d && c - d >= 0) can_want(sh_list[c - d]); }
    }
    if (s == SC_DETAIL) { spring_step(&dt_spin, 0, dt, 80, 70); can_want(dt_film); }
    lut_preview_tick(); detail_preview_tick();
}
int menu_animating(void)
{
    if (!g_open) return s9_animating();                                       /* S9: */
    int s = stk[sp].scr, m = 0;
    if (s == SC_HOME || s == SC_PAGE || s == SC_LUT) m |= (L.scroll.x != L.scroll_to << 16) || L.hl.x != L.y[L.sel] << 16 || L.hlh.x != L.h[L.sel] << 16;
    if (s == SC_PAGE) for (int i = 0; i < nvr; i++) m |= knob[i].v != 0;
    if (s == SC_SHELF) m |= sh_pos.v != 0 || sh_pos.x != (sh_target << 16) || sh_drop.x != 0 || sh_loading;
    if (s == SC_HOME) m |= home_spin.x != 0;
    if (s == SC_DETAIL) m |= dt_spin.x != 0;
    if (s == SC_APP) m = 1;
    if (s == SC_HOME || s == SC_PAGE || s == SC_LUT) m |= L.fling != 0;
    m |= sh_fling != 0 || (picker && pick_list && sh_scroll.x != sh_scroll_to << 16);
    m |= sheet.x != ((picker || confirm || adj) ? Q16(1) : 0) || iris_on() || (tr_on && now - tr_t0 < 60) || tc.down || now - help_t0 < 300 || ui_toast_active(now);
    m |= lp_want != lp_idx;
    return m;
}
/* ---------------------------------------------------------------- drawing: shared */
static void pill_text(char *b, const char *end)
{
    b[0] = 0;
    if (cfg.look > 0 && cfg.look <= look_count()) s_catn(b, film_name(cfg.look), end);
    if (cfg.lut > 0 && cfg.lut <= n_luts) s_catn(b, b[0] ? "  +  LUT" : "LUT", end);
}
static void status(const char *title)
{
    char pill[48]; pill_text(pill, pill + sizeof pill);
    ui_topbar(title, sp > 0 || s9_ret != 0, 0, pill, pressed_id(), 1);
}
static void status_slim(const char *title, int peek)           /* shelf and detail: their own art row, same big buttons */
{
    char pill[48], t[24]; pill_text(pill, pill + sizeof pill); upper(t, title, sizeof t);
    ui_topbar(t, sp > 0 || s9_ret != 0, 1, peek ? pill : 0, pressed_id(), peek);
}
static void icon_at(int ic, int cx, int cy, u32 c) { if (ic & 0x1000) ui_icon(ic & 0xfff, cx, cy, c); else if (ic >= 0 && ic < IC_COUNT) g_icon(icons_M, ic, cx - 14, cy - 14, c); }
static void more_marks(void)
{
    int sc = L.scroll.x >> 16, act = tc.down && tc.mode == M_SCROLL || L.fling != 0;
    ui_scrollbar(L.x + L.w + 2, L.top + 6, L.vis - 12, sc, L.vis, L.y[L.n], act);
    if (sc < list_max_scroll() - 2) { g_vgrad(L.x, L.top + L.vis - 18, L.w, 18, 0, ALPHA(ui_gray(8), 200)); }   /* a soft edge: more below */
}
static int row_y(int i) { return L.top + L.y[i] - (L.scroll.x >> 16); }
static int band_vis(int y0, int y1) { int a, b; if (!g_rows(&a, &b)) return 0; return y1 > a && y0 < b; }   /* touch pass: skip what the current band cannot show */
static void header_row(const char *label, int y, int count)
{
    char b[48]; upper(b, label, sizeof b);
    int w = g_textb(&F_XS, P_X + 20, y + HDR_H - 12, b, C_TEXT3, 48);
    if (count > 0) { char c[12]; fmt_int(c, count); w += 10 + g_textb(&F_XS, P_X + 30 + w, y + HDR_H - 12, c, C_ACCENT2, 16); }
    g_fill(P_X + 32 + w, y + HDR_H - 16, P_W - 52 - w, 1, C_SEP);
}
static void section_dots(void)
{
    if (!section_page()) return;
    int n = 0, cur = 0; for (int i = 0; i < nsects; i++) if (sects[i].kind == SK_PAGES) { if (i == stk[sp].sect) cur = n; n++; }
    int x0 = P_X + P_W / 2 - (n * 14) / 2;
    for (int k = 0; k < n; k++) { if (k == cur) g_rrect(x0 + k * 14 - 4, TOP_H + 8, 14, 4, 2, C_ACCENT); else g_disc((x0 + k * 14 + 3) * 256, (TOP_H + 10) * 256, 2 * 256 + 64, ui_gray(60)); }
}
/* ---------------------------------------------------------------- settings page */
static const char *set_label(const item *it)
{
    if (!it) return "Open";
    switch (it->type) { case IT_TOGGLE: return "Toggle"; case IT_INT: return "Step"; case IT_CHOICE: return it->nch <= 3 ? "Change" : "Choose"; case IT_ACTION: return it->flags & FL_DANGER ? "Run…" : "Run"; case IT_SUB: return "Open"; default: return "Open"; }
}
static void tag(int x, int cy, const char *t, u32 c) { int w = g_textb_w(&F_XS, t, 24) + 12; g_rframe(x, cy - 10, w, 20, 10, 1, c); g_textb(&F_XS, x + 6, cy + 5, t, c, 24); }
static void chev(int x, int cy, u32 c) { g_line8((x - 4) * 256, (cy - 8) * 256, (x + 3) * 256, cy * 256, 560, c); g_line8((x + 3) * 256, cy * 256, (x - 4) * 256, (cy + 8) * 256, 560, c); }
/* a number: its value in a pill (it can be dragged sideways, a tap opens the adjust sheet), a small track for short ranges */
static int value_pill(int rx, int cy, const char *b, int sel)
{
    int w = g_textb_w(&F_MDB, b, 0) + 28; if (w < 64) w = 64;
    g_rrect(rx - w, cy - 19, w, 38, 19, sel ? ui_gray(36) : ui_gray(24));
    g_textb_c(&F_MDB, rx - w / 2, cy + 7, b, sel ? C_ACCENT : C_TEXT, 0);
    return w;
}
static int label_fit(int x, int base, const char *s, u32 c, int room)
{
    if (g_textb_w(&F_ROW, s, 0) <= room) return g_textb(&F_ROW, x, base, s, c, 0);
    return g_textb_fit(&F_MDB, x, base - 1, s, c, 0, room);
}
static void prow(int i, int y, int sel)
{
    const item *it = vr[i].it; char b[64];
    if (it->type == IT_HEADER) { header_row(it->label, y, 0); return; }
    int h = L.h[i], cy = y + h / 2, base = cy + 8, rx = P_X + P_W - 18, lx = P_X + 20, right = 0, research = it->flags & FL_RESEARCH;
    u32 lc = research ? C_TEXT3 : sel ? C_TEXT : ui_gray(205);
    value_text(it, b);
    if (research) { right = 0; }
    else switch (it->type) {
    case IT_TOGGLE: ui_switch(rx, cy, knob[i].x >> 4); right = 76; break;
    case IT_INT: {
        int w = value_pill(rx, cy, b, sel);
        if (!is_wide_int(it) && it->val) {
            int pw = w > 84 ? w : 84;
            int zero = it->min < 0 && it->max > 0 ? (-it->min << 12) / (it->max - it->min) : 0, st = it->step ? it->step : 1, ticks = (it->max - it->min) / st;
            ui_slider(rx - pw - 14 - 104, 104, cy, knob[i].x >> 4, zero, ticks <= 12 ? ticks : (zero ? 2 : 0), sel);
            right = pw + 132;
        } else right = w + 14;
        break; }
    case IT_CHOICE: {
        int w = g_textb_w(&F_MDB, b, 0); if (w > 200) w = 200;
        g_textb_fit(&F_MDB, rx - 20 - w, base, b, sel ? C_ACCENT : C_TEXT2, 0, 200); chev(rx - 4, cy, sel ? C_ACCENT : C_TEXT3); right = w + 34; break; }
    case IT_SUB: chev(rx - 4, cy, sel ? C_ACCENT : C_TEXT3); right = 20; if (b[0]) right += 10 + g_textb_r(&F_MD, rx - 22, base, b, C_TEXT3, 0); break;
    case IT_ACTION: chev(rx - 4, cy, sel ? C_ACCENT : C_TEXT3); right = 20; if (b[0]) right += 10 + g_textb_r(&F_MDB, rx - 22, base, b, sel ? C_ACCENT : C_TEXT2, 0); break;
    case IT_INFO: if (b[0]) { right = g_textb_w(&F_MD, b, 0) > 230 ? 230 : g_textb_w(&F_MD, b, 0); g_textb_fit(&F_MD, rx - right, base, b, C_TEXT3, 0, 230); } break;
    }
    int room = rx - right - 14 - lx, w = label_fit(lx, base, it->label, lc, room);
    if (research && w + 60 < room + 40) tag(lx + w + 10, cy, "SOON", C_TEXT3);
    else if ((it->flags & FL_NEW) && w + 56 < room) tag(lx + w + 10, cy, "NEW", C_ACCENT2);
}
static void preview_item(const vrow *v)
{
    const item *it = v->it; int cx = PV_X + PV_W / 2; char b[64];
    if (v->pg && v->pg->side && v->idx >= 0) { v->pg->side(v->pg, v->idx, PV_X, PV_Y, PV_W, PV_H); return; }
    if (it->flags & FL_EXP) g_textb_c(&F_XS, cx, PV_Y + 26, "EXPERIMENTAL", C_ACCENT2, 40);
    if (it->flags & FL_RESEARCH) g_textb_c(&F_XS, cx, PV_Y + 26, "COMING LATER", C_TEXT3, 40);
    if (it->icon >= 0) g_icon(icons_M, it->icon, cx - 14, PV_Y + 44, C_ACCENT); else ui_icon(ICON_SYSTEM, cx, PV_Y + 58, C_ACCENT);
    value_text(it, b);
    if (!b[0]) s_cat(b, tr(it->type == IT_SUB ? "Open" : it->type == IT_ACTION ? "Run" : it->label));
    g_textb_cfit(&F_LG, cx, PV_Y + 112, b, C_TEXT, 0, PV_W - 24);
    int hy = PV_Y + 146;
    if (it->type == IT_CHOICE && it->val && it->choices && !(it->flags & FL_RESEARCH)) {          /* the choices around the current one */
        int cur = clampi(*it->val, 0, it->nch - 1), first = clampi(cur - 2, 0, it->nch > 5 ? it->nch - 5 : 0);
        for (int k = 0; k < 5 && first + k < it->nch; k++) { int c = first + k; g_textb_cfit(&F_SM, cx, hy + k * 22, it->choices[c], c == cur ? C_ACCENT : C_TEXT3, 0, PV_W - 28); }
        hy += 5 * 22 + 8;
    } else if (it->type == IT_INT && it->val) {
        char r[40], t[12]; r[0] = 0; fmt_int(t, it->min); s_cat(r, t); s_cat(r, " to "); fmt_int(t, it->max); s_cat(r, t); if (it->unit) s_cat(r, it->unit);
        g_textb_cfit(&F_XS, cx, hy, r, C_ACCENT2, 32, PV_W - 24); hy += 26;
    } else if (it->type == IT_SUB && it->sub) {
        const page *q = it->sub; int k = 0;
        for (int j = 0; j < q->n && k < 4; j++) if (q->items[j].type != IT_HEADER) { g_textb_cfit(&F_SM, cx, hy + k * 22, q->items[j].label, C_TEXT3, 0, PV_W - 28); k++; }
        if (q->n > 4) g_textb_c(&F_SM, cx, hy + k * 22, "…", C_TEXT3, 0);
        hy += 5 * 22 + 8; if (hy > PV_Y + PV_H - 70) hy = PV_Y + PV_H;
    }
    int lines = (PV_Y + PV_H - 34 - hy) / 22; if (lines > 6) lines = 6;
    if (lines > 0 && it->help) ui_wrap(&F_SM, it->help, PV_X + 14, hy + (it->type == IT_INT ? 0 : 6), PV_W - 28, 22, C_TEXT2, 1, lines);
    ui_caption(cx, PV_Y + PV_H - 14, it->label, PV_W - 16);
}
/* the rows of the current list: highlight, rows, separators, targets (the visible part of every selectable row) */
static void draw_list_rows(void (*row)(int, int, int), int (*scrub)(int))
{
    g_clip(0, L.top, PV_X - 6, L.vis);
    int sc = L.scroll.x >> 16, pid = pressed_id();
    if (L.n) ui_row_highlight(L.x, L.w, L.top + (L.hl.x >> 16) - sc, L.hlh.x >> 16);
    for (int i = 0; i < L.n; i++) {
        int y = row_y(i); if (y + L.h[i] < L.top - 2 || y > L.top + L.vis + 2) continue;
        if (band_vis(y - 2, y + L.h[i] + 2)) {
            if (pid == HT(T_ROW, i)) ui_press_fill(L.x, y + 2, L.w, L.h[i] - 4, 14);
            row(i, y, i == L.sel);
            if (i < L.n - 1 && i != L.sel && i + 1 != L.sel && L.h[i] != HDR_H && L.h[i + 1] != HDR_H) g_fill(L.x + 20, y + L.h[i], L.w - 40, 1, C_SEP); }
        if (list_ok(i)) { int y0 = y < L.top ? L.top : y, y1 = y + L.h[i] > L.top + L.vis ? L.top + L.vis : y + L.h[i];
            if (y1 - y0 > 8) ui_hit(L.x, y0, L.w, y1 - y0, HT(T_ROW, i), HK_LIST | (y1 - y0 < L.h[i] ? HK_CLIPPED : 0) | (scrub && scrub(i) ? HK_SCRUB : 0)); }
    }
    g_noclip(); more_marks();
}
static int page_scrub(int i) { const item *it = vr[i].it; return it->type == IT_INT && it->val && !(it->flags & FL_RESEARCH); }
static void list_fit(void) { L.vis = LIST_H; if (L.scroll_to > list_max_scroll()) L.scroll_to = list_max_scroll(); }
static void scrub_bubble(void)
{
    if (!(tc.down && tc.mode == M_SCRUB)) return;
    const item *it = scrub_item(); if (!it) return; char b[32]; value_text(it, b);
    int r = tc.id & 0xfff, y = row_y(r); ui_bubble(clampi(tc.x, 60, PV_X - 60), y + 4, b);
}
static void draw_page(void)
{
    list_fit();
    can_backdrop(); status(stk[sp].pg ? stk[sp].pg->title : v_title);
    section_dots();
    g_rrect(PV_X, PV_Y, PV_W, PV_H, 16, C_CARD);
        { int moving = (tc.mode == M_SCROLL) || ((L.scroll.x >> 16) != L.scroll_to) || L.fling != 0 || ((L.hl.x >> 16) != L.y[L.sel]);   /* while scrolling or gliding skip the heavy preview; it fills in once settled */
          if (L.n && !moving) { g_clip(PV_X, PV_Y, PV_W, PV_H); preview_item(&vr[L.sel]); g_noclip(); } }
        draw_list_rows(prow, page_scrub);
    const item *it = L.n ? vr[L.sel].it : 0;
    int hm = pages_is_hsl(stk[sp].pg);
    if (hm >= 0) {
        int pw = (PV_W - 32 - 8) / 3, py = PV_Y + 254;
        for (int m = 0; m < 3; m++) ui_hit(PV_X + 16 + m * (pw + 4), py - 6, pw, 40, HT(T_HSLTAB, m), 0);
        if (touch_mode) {
            int pid = pressed_id();
            ui_button(PV_X + 16, PV_Y + 300, PV_W - 32, 42, "Zero band", 0, 0, pid == HT(T_HSLZERO, 0));
            ui_hit(PV_X + 12, PV_Y + 294, PV_W - 24, 54, HT(T_HSLZERO, 0), 0);
        }
    }
    if (!touch_mode) {
        if (hm >= 0) { static const hint hh[] = { { "^v", "Select", K_DOWN }, { "<>", "Change", K_RIGHT }, { "PLAY", "H/S/L", K_PLAY }, { "AF", "Reset", K_AFAE }, { "Fn2", "Back", K_FN2 }, { "DISP", "Peek", K_DISP } }; ui_hints(hh, 6); }
        else { hint h[] = { { "^v", "Select", K_DOWN }, { "<>", "Change", K_RIGHT }, { "SET", set_label(it), K_MENU }, { "Fn2", "Back", K_FN2 }, { "DISP", "Peek", K_DISP } }; ui_hints(h, 5); }
    }
    scrub_bubble();
}
/* ---------------------------------------------------------------- home */
static const char *sect_sub(int i, char *b, const char *end)
{
    const section *s = &sects[i]; char t[48]; b[0] = 0;
    if (s->kind == SK_SHELF) { if (cfg.look) { s_catn(b, film_name(cfg.look), end); s_catn(b, tr(" loaded"), end); } else s_catn(b, tr("Camera style"), end); s_catn(b, "  ·  ", end); fmt_int(t, look_count() + 1); s_catn(b, t, end); s_catn(b, tr(" films on the shelf"), end); return b; }
    if (s->kind == SK_LUT) { if (cfg.lut > 0 && cfg.lut <= n_luts) { s_catn(b, lut_name[cfg.lut - 1], end); }
        else { s_catn(b, tr("Off  ·  "), end); fmt_int(t, n_luts); s_catn(b, t, end); s_catn(b, tr(" LUTs"), end); } return b; }
    if (s->ntabs == 1 && s_has(s->title, "colour & fx")) {
        int hsl_on = mixer_active() || hsl_luma_active();
        int fx_on = (still_border != 0) || (still_date != 0) || (still_glow != 0);
        if (hsl_on && fx_on) s_catn(b, tr("HSL  ·  Still FX"), end);
        else if (hsl_on) s_catn(b, "HSL", end);
        else if (fx_on) s_catn(b, tr("Still FX active"), end);
        else if (s->sub) s_catn(b, s->sub, end);
        return b;
    }
    int k = 0;                                                        /* what is switched on here */
    for (int j = 0; j < s->ntabs && k < 2; j++) { const page *p = g_tabs[s->tabs[j]];
        for (int q = 0; q < p->n && k < 2; q++) { const item *it = &p->items[q]; if (!it->val || (it->flags & FL_RESEARCH)) continue;
            if (it->type == IT_TOGGLE && *it->val) { s_catn(b, k ? "  ·  " : "", end); s_catn(b, tr(it->label), end); k++; } } }
    if (!k && s->sub) s_catn(b, s->sub, end);
    return b;
}
static void home_tile(int i, int focus, int pressed)
{
    const section *s = &sects[i]; int x, y, w, h; char b[128]; tile_rect(i, &x, &y, &w, &h);
    ui_hit(x, y, w, h, HT(T_TILE, i), 0);
    if (!band_vis(y - 4, y + h + 4)) return;
    g_rrect(x, y, w, h, 16, pressed ? ui_gray(30) : C_CARD);
    if (pressed) ui_press_fill(x, y, w, h, 16);
    int on = (s->kind == SK_LUT && cfg.lut > 0) || (s->ntabs == 1 && s_has(s->title, "colour & fx") && (mixer_active() || hsl_luma_active() || still_border || still_date || still_glow));
    icon_at(s->icon, x + 32, y + 32, focus || on ? C_ACCENT : C_TEXT2);
    if (on) g_disc((x + w - 22) * 256, (y + 22) * 256, 5 * 256, C_ACCENT);
    sect_sub(i, b, b + sizeof b);
    if (g_textb_w(&F_MDB, s->title, 0) > w - 30) ui_wrap(&F_MDB, s->title, x + 18, y + h - 42, w - 30, 24, C_TEXT, 0, 2);   /* narrow tile: the title on two lines */
    else { g_textb_fit(&F_MDB, x + 18, y + h - 36, s->title, C_TEXT, 0, w - 30); g_textb_fit(&F_XS, x + 18, y + h - 15, b, C_TEXT3, 8, w - 30); }
    if (focus) g_rframe(x - 3, y - 3, w + 6, h + 6, 19, 2, C_ACCENT);
}
static void film_card(int focus_card, int focus_ft, int pid)
{
    int cx = HC_X + HC_W / 2, ch = HC_H - FT_H; char b[64], t[16];
    g_rrect(HC_X, HC_Y, HC_W, HC_H, 18, C_CARD);
    if (pid == HT(T_CARD, 0)) ui_press_fill(HC_X, HC_Y, HC_W, ch, 18);
    if (!cfg.look) {
        g_rframe(cx - 32, HC_Y + 44, 64, 106, 12, 2, ui_gray(48));
        g_textb_cfit(&F_LG, cx, HC_Y + 190, "No film", C_TEXT, 0, HC_W - 16);              /* phase 4: translations may be longer */
        g_textb_cfit(&F_SM, cx, HC_Y + 214, "Camera colour", C_TEXT3, 0, HC_W - 16);
        g_textb_cfit(&F_SM, cx, HC_Y + 236, "Tap to load a film", C_ACCENT2, 0, HC_W - 16);
    } else {
        g_textb_c(&F_XS, cx, HC_Y + 24, "IN CAMERA", C_TEXT3, 48);
        can_pose p = { cx * 256, HC_Y + 150, 150, home_spin.x, 256, 256, 0, 56 };
        can_shadow(cx, HC_Y + 150, can_width(150) * 6 / 10, 7 * 150 / 256 + 2, 150);
        can_draw(cfg.look, &p);
        /* the strength line must end inside the card zone (ch): at sy + 30 its baseline sat at HC_Y + 256, under the
         * focus frame's bottom edge (HC_Y + ch - 2 .. ch); the block is moved up 10 px and tightened to end at ch - 10 */
        int y = HC_Y + 174; upper(b, film_brand(cfg.look), sizeof b);
        g_textb_cfit(&F_XS, cx, y, b, C_ACCENT, 48, HC_W - 20);
        g_textb_cfit(&F_LG, cx, y + 28, film_name(cfg.look), C_TEXT, 0, HC_W - 20);
        int n = 20, fw = 6, gap = 2, sw = n * (fw + gap) - gap, sx = cx - sw / 2, sy = y + 40, lit = (cfg.look_strength + 4) / 5;
        for (int i = 0; i < n; i++) g_fill(sx + i * (fw + gap), sy, fw, 10, i < lit - 1 ? C_ACCENT2 : i == lit - 1 ? C_ACCENT : ui_gray(30));
        b[0] = 0; fmt_int(t, cfg.look_strength); s_cat(b, t); s_cat(b, tr("%  ·  LUT ")); s_cat(b, tr(cfg.lut ? "On" : "Off"));
        g_textb_c(&F_SM, cx, HC_Y + ch - 10, b, C_TEXT2, 0);
    }
    if (focus_card) g_rframe(HC_X - 3, HC_Y - 3, HC_W + 6, ch + 3, 20, 2, C_ACCENT);
    ui_hit(HC_X, HC_Y, HC_W, ch, HT(T_CARD, 0), 0);
    g_fill(HC_X + 16, HC_Y + ch, HC_W - 32, 1, C_SEP);
    ui_button(HC_X + 14, HC_Y + ch + 20, HC_W - 28, 56, "Fine-tune", 0, focus_ft, pid == HT(T_FT, 0));
    ui_hit(HC_X, HC_Y + ch, HC_W, FT_H, HT(T_FT, 0), 0);
}
static void draw_home(void)
{
    can_backdrop(); status("NOVA");
    int pid = pressed_id(), kf = !touch_mode;
    film_card(kf && !home_ft && L.sel == 0, kf && home_ft, pid);
    for (int i = 1; i < nsects; i++) home_tile(i, kf && !home_ft && L.sel == i, pid == HT(T_TILE, i));
    if (!touch_mode) { hint h[] = { { "<>", "Move", K_RIGHT }, { "^v", "Move", K_DOWN }, { "SET", "Open", K_MENU }, { "AF", (cfg.look || cfg.lut) ? "Unload" : (feat_looks_can_restore() ? "Restore" : "Unload"), K_AFAE }, { "Fn2", "Close", K_FN2 }, { "DISP", "Peek", K_DISP } }; ui_hints(h, 6); }
}
/* ---------------------------------------------------------------- Live LUT */
static const char *lut_src(int i) { return lut_group[i] >= N_LUT_GROUPS - 1 ? "Card" : LUT_GROUP[lut_group[i]]; }
static void lrow(int i, int y, int sel)
{
    int h = L.h[i], rx = P_X + P_W - 18, lx = P_X + 20, cy = y + h / 2; char b[48], c[24];
    u32 lc = sel ? C_TEXT : ui_gray(205);
    switch (lr_kind[i]) {
    case LR_HEADER: { int g = lr_val[i]; const char *lbl = g == -2 ? "Favourites" : g == -1 ? "On the card" : LUT_GROUP[g]; header_row(lbl, y, lut_cat_count(g)); return; }
    case LR_BASE: { int card = cfg.lut > 0 && feat_lut_is_card(cfg.lut - 1); const char *v = card ? (feat_lut_base(cfg.lut - 1) ? "V-Log L" : "Camera style") : "Rec.709";
        g_textb(&F_ROW, lx, cy - 2, "Input base", lc, 0); g_textb(&F_XS, lx, cy + 22, card ? "OF THE ACTIVE CARD LUT" : "BUILT-IN: CAMERA STYLE", C_TEXT3, 24);
        if (card) value_pill(rx, cy, v, sel); else g_textb_r(&F_MDB, rx, cy + 7, v, C_TEXT3, 0); break; }
    case LR_OFF:
        g_textb(&F_ROW, lx, cy - 2, "Off", lc, 0); g_textb(&F_XS, lx, cy + 22, "CAMERA COLOUR", C_TEXT3, 24);
        g_ring((rx - 12) * 256, cy * 256, 12 * 256, 2 * 256, cfg.lut ? ui_gray(90) : C_ACCENT); if (!cfg.lut) g_disc((rx - 12) * 256, cy * 256, 6 * 256, C_ACCENT); break;
    case LR_STRENGTH: {
        g_textb(&F_ROW, lx, cy + 8, "Opacity", lc, 0);
        fmt_int(c, ui_lut_strength); s_cat(c, "%"); int w = value_pill(rx, cy, c, sel);
        ui_slider(rx - w - 14 - 120, 120, cy, ui_lut_strength * 4096 / 100, 0, 10, sel); break; }
    case LR_MODE: { const item *it = lut_mode_item; value_text(it, b); int w = g_textb_w(&F_MDB, b, 0);
        label_fit(lx, cy + 8, it->label, lc, rx - w - 50 - lx);
        g_textb_r(&F_MDB, rx - 20, cy + 7, b, sel ? C_ACCENT : C_TEXT2, 0); chev(rx - 4, cy, sel ? C_ACCENT : C_TEXT3); break; }
    case LR_LUT: { int k = lr_val[i], on = cfg.lut == k + 1;
        label_fit(lx, cy - 2, lut_name[k], on ? C_ACCENT : lc, rx - (on ? 80 : 20) - lx);
        upper(b, lut_src(k), sizeof b); s_cat(b, feat_lut_base(k) ? "  ·  V-LOG" : "  ·  709"); g_textb(&F_XS, lx, cy + 22, b, C_TEXT3, 24);
        if (on) { g_rrect(rx - 56, cy - 15, 56, 30, 15, C_ACCENT); g_textb_c(&F_XS, rx - 28, cy + 5, "ON", ui_gray(14), 24); }
        if (fav_lut(k)) icon_at(IC_STAR, P_X + P_W - 86, cy, C_ACCENT); break; }
    case LR_CAT: { int cat = lr_val[i]; const char *nm = cat == -2 ? "Favourites" : cat == -1 ? "On the card" : LUT_GROUP[cat];
        int ic = cat == -2 ? IC_STAR : cat == -1 ? IC_SD_CARD : IC_LAYERS;
        icon_at(ic, lx + 16, cy, sel ? C_ACCENT : C_TEXT2);
        label_fit(lx + 46, cy + 8, tr(nm), lc, rx - 92 - (lx + 46));
        fmt_int(c, lut_cat_count(cat)); g_textb_r(&F_MDB, rx - 26, cy + 7, c, C_TEXT3, 0);
        chev(rx - 4, cy, sel ? C_ACCENT : C_TEXT3); return; }
    case LR_CATSET: { g_textb(&F_ROW, lx, cy - 2, "Settings", lc, 0); g_textb(&F_XS, lx, cy + 22, "OFF, OPACITY, INPUT BASE", C_TEXT3, 24);
        chev(rx - 4, cy, sel ? C_ACCENT : C_TEXT3); return; }
    }
}
static int lut_scrub(int i) { return lr_kind[i] == LR_STRENGTH; }
static void preview_lut(void)
{
    int cx = PV_X + PV_W / 2, idx = lp_idx; char b[40];
    const char *nm = idx >= 0 && idx < n_luts ? lut_name[idx] : "No LUT";
    g_textb_cfit(&F_MDB, cx, PV_Y + 32, nm, C_TEXT, 0, PV_W - 24);
    upper(b, idx >= 0 && idx < n_luts ? lut_src(idx) : "Camera colour", sizeof b); g_textb_cfit(&F_XS, cx, PV_Y + 52, b, C_ACCENT2, 32, PV_W - 24);
    int x0 = PV_X + 14, y0 = PV_Y + 68, pw = (PV_W - 28 - 5 * 4) / 6, ph = 28;
    for (int i = 0; i < 24; i++) { int x = x0 + (i % 6) * (pw + 4), y = y0 + (i / 6) * (ph + 4);
        g_rrect(x, y, pw, ph, 4, lp_patch[i]);
        if (lp_ok) { int t[6] = { (x + 2) * 256, (y + 2) * 256, (x + 12) * 256, (y + 2) * 256, (x + 2) * 256, (y + 12) * 256 }; g_convex(t, 3, lp_orig[i]); } }
    int wy = y0 + 4 * (ph + 4) + 10, ww = PV_W - 28;
    for (int i = 0; i < 11; i++) { int xa = x0 + i * ww / 11, xb = x0 + (i + 1) * ww / 11; g_fill(xa, wy, xb - xa, 22, lp_wedge[i]); }
    g_rframe(x0 - 1, wy - 1, ww + 2, 24, 2, 1, ui_gray(60));
    int k = L.n ? lr_kind[L.sel] : 0;
    const char *h = k == LR_OFF ? "Switch the 3D LUT stage off: the camera's own colour" : k == LR_STRENGTH ? "0% = the base only (camera style, or plain V-Log L), 100% = the full LUT" : k == LR_BASE ? "V-Log L: NOVA sets the V-Log L curve and feeds the LUT V-Log, as Lumix Real Time LUTs"
                  : k == LR_MODE ? (lut_mode_item->help ? lut_mode_item->help : "") : k == LR_CAT ? "Open this category of LUTs" : k == LR_CATSET ? "Off, opacity, input base and LUT input mode" : "Tap to load it into the camera's 9x9x9 colour table, tap again to switch it off";
    int bot = PV_Y + PV_H - (touch_mode && lut_level == 1 ? 56 : 0);
    int lines = (bot - 40 - (wy + 44)) / 21; if (lines > 0) ui_wrap(&F_SM, h, PV_X + 14, wy + 50, PV_W - 28, 21, C_TEXT2, 1, lines > 5 ? 5 : lines);
    if (lp_want != lp_idx) g_textb_c(&F_XS, cx, bot - 14, "READING THE CARD…", C_TEXT3, 32);
    else { b[0] = 0; s_cat(b, tr("OPACITY ")); char t[8]; fmt_int(t, ui_lut_strength); s_cat(b, t); s_cat(b, "%"); g_textb_c(&F_XS, cx, bot - 14, lp_ok ? b : "LUT PREVIEW", C_TEXT3, 40); }
}
static void draw_lut(void)
{
    list_fit();
    const char *title = lut_level == 0 ? "Live LUT" : lut_level == 2 ? "LUT settings" : (lut_cat == -2 ? "Favourites" : lut_cat == -1 ? "On the card" : LUT_GROUP[lut_cat]);
    can_backdrop(); status(title);
    g_rrect(PV_X, PV_Y, PV_W, PV_H, 16, C_CARD); g_clip(PV_X, PV_Y, PV_W, PV_H); preview_lut(); g_noclip();
    draw_list_rows(lrow, lut_scrub);
    int k = L.n ? lr_kind[L.sel] : 0;
    if (!touch_mode) {
        if (lut_level == 0) { hint h[] = { { "^v", "Select", K_DOWN }, { ">", "Open", K_RIGHT }, { "Fn2", "Back", K_FN2 }, { "DISP", "Peek", K_DISP } }; ui_hints(h, 4); }
        else if (lut_level == 2) { hint h[] = { { "^v", "Select", K_DOWN }, { "<>", "Change", K_RIGHT }, { "SET", "Apply", K_MENU }, { "Fn2", "Back", K_FN2 } }; ui_hints(h, 4); }
        else {
            static const hint hl_on[]  = { { "^v", "Select", K_DOWN }, { "SET", "Off",  K_MENU }, { "AF", "Fav", K_AFAE }, { "PLAY", "Settings", K_PLAY }, { "<", "Back", K_LEFT }, { "DISP", "Peek", K_DISP } };
            static const hint hl_off[] = { { "^v", "Select", K_DOWN }, { "SET", "Load", K_MENU }, { "AF", "Fav", K_AFAE }, { "PLAY", "Settings", K_PLAY }, { "<", "Back", K_LEFT }, { "DISP", "Peek", K_DISP } };
            ui_hints((k == LR_LUT && cfg.lut == lr_val[L.sel] + 1) ? hl_on : hl_off, 6);
        }
    }
    else if (lut_level == 1) {                          /* touch: compact Fav & Settings inside the bottom of the preview card (no overlap) */
        int on = L.n && L.sel < nlr && lr_kind[L.sel] == LR_LUT && fav_lut(lr_val[L.sel]);
        int bw = (PV_W - 22) / 2, by = PV_Y + PV_H - 48, pid = pressed_id();
        ui_button(PV_X + 8, by, bw, 40, on ? "Favourited" : "Fav", on, 0, pid == HT(T_FAV, 0));
        ui_hit(PV_X + 4, by - 8, bw + 6, 56, HT(T_FAV, 0), 0);
        ui_button(PV_X + 14 + bw, by, bw, 40, "Settings", 0, 0, pid == HT(T_LUTSET, 0));
        ui_hit(PV_X + 12 + bw, by - 8, bw + 8, 56, HT(T_LUTSET, 0), 0);
    }
    if (tc.down && tc.mode == M_SCRUB) { char c[12]; fmt_int(c, ui_lut_strength); s_cat(c, "%"); ui_bubble(clampi(tc.x, 60, PV_X - 60), row_y(tc.id & 0xfff) + 4, c); }
}
/* ---------------------------------------------------------------- film shelf (fos_shelf.c) */
static const char *film_desc(int f) { if (f <= 0) return "No film: the camera's own Photo Style"; const filmspec *s = can_spec(f); return s->desc[0] ? s->desc : look_get(f)->desc; }
static void draw_static(int alpha)
{
    int nv = 0, tw_raw = 0;
    for (int oi = 0; oi < SH_COUNT; oi++) { int g = shelf_order[oi]; if (shelf_visible(g)) { tw_raw += g_textb_w(&F_XS, shelf_names[g], 64); nv++; } }
    int gap = nv >= 8 ? 16 : nv >= 7 ? 20 : 28;
    int tw = tw_raw + (nv > 1 ? (nv - 1) * gap : 0);
    int tx = 360 - tw / 2, cx[SH_COUNT], gs[SH_COUNT], k0 = 0;
    for (int oi = 0; oi < SH_COUNT; oi++) if (shelf_visible(shelf_order[oi])) { int g = shelf_order[oi]; int w = g_textb_w(&F_XS, shelf_names[g], 64);
        g_textb(&F_XS, tx, TABS_Y, shelf_names[g], ALPHA(g == sh_group ? C_ACCENT : C_TEXT3, alpha), 64);
        if (g == sh_group) g_rrect(tx + w / 2 - 8, TABS_Y + 6, 16, 3, 1, ALPHA(C_ACCENT, alpha)); cx[k0] = tx + w / 2; gs[k0++] = g; tx += w + gap; }
    if (alpha == 255) for (int k = 0; k < k0; k++) {          /* non-overlapping midpoint touch targets on the tab strip */
        int a = k ? (cx[k - 1] + cx[k]) / 2 : cx[k] - 44, b = k < k0 - 1 ? (cx[k] + cx[k + 1]) / 2 : cx[k] + 44;
        if (a < 16) a = 16; if (b > SCR_W - 16) b = SCR_W - 16;
        if (b > a) ui_hit(a, TABS_Y - 14, b - a, 42, HT(T_SHTAB, gs[k]), 0); }
    static const char *lab[3] = { "ISO", "PROCESS", "TYPE" };
    for (int i = 0; i < 3; i++) { int ex = i == 2;
        g_rrect(chip_x[i], CHIPS_Y, chip_w[i], 26, 13, ALPHA(ex ? ui_gray(24) : ui_gray(17), alpha));
        g_rframe(chip_x[i], CHIPS_Y, chip_w[i], 26, 13, 1, ALPHA(ex ? C_ACCENT2 : ui_gray(46), alpha));
        g_textb(&F_XS, chip_x[i] + 12, CHIPS_Y + 18, lab[i], ALPHA(C_TEXT3, alpha), 24); }
    int n = sh_n, step = n > 40 ? 8 : 12, x0 = 360 - n * step / 2;
    for (int i = 0; i < n; i++) g_disc((x0 + i * step + step / 2) * 256, DOTS_Y * 256, 2 * 256, ALPHA(ui_gray(60), alpha));
}
static void draw_canisters(int lift_mid, int spread, int fade_sides, int leader_mid)
{
    struct { int i, d; } o[8]; int n = 0;
    for (int i = 0; i < sh_n && n < 8; i++) { int d = (i << 16) - sh_pos.x; if (ABS(d) > Q16(24) / 10) continue; o[n].i = i; o[n].d = d; n++; }
    for (int a = 0; a < n; a++) for (int b = a + 1; b < n; b++) if (ABS(o[b].d) > ABS(o[a].d)) { int ti = o[a].i, td = o[a].d; o[a] = o[b]; o[b].i = ti; o[b].d = td; }
    for (int k = 0; k < n; k++) {
        int f = sh_list[o[k].i], d = o[k].d, mid = ABS(d) < 32768; can_pose p;
        pose_of(d, &p, mid ? lift_mid : 0, spread);
        if (!mid) p.light = p.light * (4096 - fade_sides) >> 12;
        if (sh_drop.x > 100) { int t = clampi((int)(((long long)sh_drop.x * (65536 + ABS(d) / 4)) >> 16), 0, 65536); p.floor_y -= (t * 90 >> 16) * sh_drop_dir; p.light = p.light * (65536 - t) >> 16; p.reflect = p.reflect * (65536 - t) >> 16; }
        if (mid && leader_mid) p.leader = leader_mid;
        if (p.light <= 4) continue;
        int w = can_width(p.scale);
        can_shadow(p.cx8 >> 8, p.floor_y, w * 6 / 10, 7 * p.scale / 256 + 2, 150 * p.light / 256);
        can_draw(f, &p);
        if (f && f == cfg.look && !sh_loading) {
            int cx = p.cx8 >> 8, top = p.floor_y + 4, tw = g_textb_w(&F_XS, "IN CAMERA", 24);     /* under the canister: above it are the shelf names */
            g_rrect(cx - tw / 2 - 10, top, tw + 20, 18, 9, can_ramp(R_AMBER, 186 * p.light / 256));
            g_textb_c(&F_XS, cx, top + 13, "IN CAMERA", ui_gray(14), 24);
        }
    }
}
static void draw_info(void)
{
    if (!sh_n) {                                              /* the Favourites / Recent shelves are always shown; say why they are empty */
            if (sh_group == SH_FAVOR) {
                g_textb_c(&F_XL, 360, NAME_Y, "No favourites yet", ALPHA(C_TEXT2, 255), 0);
                g_textb_c(&F_SM, 360, DESC_Y, "Press AF/AE or tap Favourite on a film", ALPHA(C_TEXT3, 255), 0);
            } else if (sh_group == SH_RECENT) {
                g_textb_c(&F_XL, 360, NAME_Y, "No recent films yet", ALPHA(C_TEXT2, 255), 0);
                g_textb_c(&F_SM, 360, DESC_Y, "Load a film and it shows up here", ALPHA(C_TEXT3, 255), 0);
            }
            return;
        }
    int place = clampi((sh_pos.x + 32768) >> 16, 0, sh_n - 1), f = sh_list[place], frac = sh_pos.x - (place << 16);
    int a = (int)((long long)clampi(65536 - ABS(frac) * 22 / 10, 0, 65536) * (65536 - clampi(sh_drop.x, 0, 65536)) >> 16) >> 4;   /* 0..4096 */
    a = (int)((long long)a * a * (3 * 4096 - 2 * a) >> 24);                                                   /* smoothstep */
    int al = a * 255 >> 12, xo = -frac * 70 >> 16; char b[32]; const filmspec *s = can_spec(f);
    if (al > 0) {
        upper(b, film_brand(f), sizeof b);
        g_textb_c(&F_XS, 360 + xo, BRAND_Y, b, ALPHA(C_ACCENT, al), 64);
        if (f >= 0 && fav_film(f)) icon_at(IC_STAR, 664 + xo, BRAND_Y - 6, ALPHA(C_ACCENT, al));
        g_textb_cfit(&F_XL, 360 + xo, NAME_Y, film_name(f), ALPHA(C_TEXT, al), 0, 680);
        g_textb_cfit(&F_SM, 360 + xo, DESC_Y, film_desc(f), ALPHA(C_TEXT2, al), 0, 680);
        b[0] = 0; fmt_int(b, s->iso);
        g_textb(&F_MDB, chip_vx[0], CHIPS_Y + 19, b, ALPHA(C_TEXT, al), 0);
        g_textb_fit(&F_MDB, chip_vx[1], CHIPS_Y + 19, s->process, ALPHA(C_TEXT, al), 0, chip_x[1] + chip_w[1] - 8 - chip_vx[1]);
        g_textb_fit(&F_MDB, chip_vx[2], CHIPS_Y + 19, s->kind, ALPHA(C_ACCENT, al), 0, chip_x[2] + chip_w[2] - 8 - chip_vx[2]);
    }
    int n = sh_n, step = n > 40 ? 8 : 12, x0 = 360 - n * step / 2, px = x0 + (clampi(sh_pos.x, 0, (n - 1) << 16) * step >> 16) + step / 2;
    g_rrect(px - 7, DOTS_Y - 2, 14, 4, 2, C_ACCENT);
}
static void draw_loading(void)
{
    int t = (int)(now - sh_load_t0), aside = ease_in_out(clamp12(t, 270)), lift = 10 * ease_out(clamp12(t, 240)) >> 12, pull = ease_in_out(clamp12(t - 150, 510));
    if (aside < 4096) draw_static(255 * (4096 - aside) >> 12);
    draw_canisters(lift, 256 + aside * 205 / 4096, aside, 256 + pull * 7 * 256 / 4096);
    int ta = ease_out(clamp12(t - 540, 270));
    if (ta > 0) { int a = ta * 255 >> 12, f = cfg.look; char b[64];
        g_textb_c(&F_XS, 360, BRAND_Y + 8, "FILM LOADED", ALPHA(C_ACCENT, a), 64);
        g_textb_c(&F_XL, 360, NAME_Y + 8 - (4096 - ta) * 12 / 4096, "Loaded", ALPHA(C_TEXT, a), 0);
        b[0] = 0; s_cat(b, film_name(f)); if (f > 0) { s_cat(b, "  ·  "); s_cat(b, look_get(f)->name); }
        g_textb_cfit(&F_SM, 360, DESC_Y + 8, b, ALPHA(C_TEXT2, a), 0, 680); }
}
static void draw_shelf(void)
{
    can_stage(FLOOR_Y, 150); status_slim("Film", 0);
    if (sh_loading) { draw_loading(); return; }
    draw_static(255);
    draw_canisters(0, 256, 0, 0);
    draw_info();
    /* touch pass: the stage zones (side canisters step, the centre one loads), the name block opens the detail */
    { static const int zx[6] = { 0, 140, 300, 420, 580, 720 }; int top = TABS_Y + 36;
      for (int z = 0; z < 5; z++) ui_hit(zx[z], top, zx[z + 1] - zx[z], FLOOR_Y + 30 - top, HT(T_CAN, 8 + z - 2), HK_NOPRESS);
      ui_hit(0, BRAND_Y - 24, SCR_W, (touch_mode ? SCR_H - 4 : HINTS_Y - 6) - (BRAND_Y - 24), HT(T_INFO, 0), HK_NOPRESS); }
    if (pressed_id() == HT(T_INFO, 0)) ui_press_fill(24, BRAND_Y - 24, SCR_W - 48, CHIPS_Y + 34 - (BRAND_Y - 24), 18);
    int f = sh_n ? sh_list[sh_target] : 0;
    if (!touch_mode) { hint h[] = { { "<>", "Film", K_RIGHT }, { "^v", "Shelf", K_DOWN }, { "SET", f && f == cfg.look ? "Unload" : "Load", K_MENU }, { "AF", "Fav", K_AFAE }, { "PLAY", "Details", K_PLAY }, { "Fn2", "Back", K_FN2 }, { "DISP", "Try live", K_DISP } }; ui_hints(h, 7); }
    else { g_textb(&F_XS, 24, SCR_H - 12, "SWIPE: FILMS  ·  AF/AE: FAVOURITE", ui_gray(70), 24);
      int pid = pressed_id();
      int fon = sh_n > 0 && f >= 0 && fav_film(f);
      ui_button(SCR_W - 300, SCR_H - 52, 136, 44, fon ? "Favourited" : "Favourite", 0, 0, pid == HT(T_FAV, 0));
      ui_hit(SCR_W - 312, SCR_H - 84, 150, 84, HT(T_FAV, 0), 0);
      ui_button(SCR_W - 148, SCR_H - 52, 136, 44, "Try live", 0, 0, pid == HT(T_PEEK, 3));   /* the shelf's peek (DISP): films load live */
      ui_hit(SCR_W - 160, SCR_H - 84, 160, 84, HT(T_PEEK, 3), 0); }
}
/* ---------------------------------------------------------------- film detail */
static short dt_ys[220], dt_yl[220]; int dt_curve_film = -1;
static void detail_curve(int x, int y, int w, int h)
{
    int W = w > 220 ? 220 : w;
    if (dt_curve_film != dt_film) { dt_curve_film = dt_film;
        static const u16 P2[17] = {65535,62757,60097,57550,55109,52773,50535,48393,46341,44376,42495,40693,38968,37316,35734,34219,32768};
        for (int i = 0; i < W; i++) { u32 st = (u32)(10 * 256) * (u32)(W - 1 - i) / (u32)(W - 1), si = st >> 8, fr = st & 255, k = fr >> 4, f = fr & 15, m = (P2[k] * (16 - f) + P2[k + 1] * f) >> 4;
            int xin = (int)(((16384u >> si) * m) >> 16); dt_ys[i] = (short)(look_curve_y(-1, xin) * h / 16384); dt_yl[i] = (short)((dt_tab_ok && dt_tab_key == dt_film * 8 + dt_var(dt_film) ? feat_film_curve_y(dt_tab, dt_strength(dt_film), xin) : look_curve_y(dt_film, xin)) * h / 16384); } }
    g_rrect(x - 6, y - 6, W + 12, h + 12, 8, ui_gray(10));
    for (int i = 1; i < 4; i++) { g_fill(x + W * i / 4, y, 1, h, C_SEP); g_fill(x, y + h * i / 4, W, 1, C_SEP); }
    for (int pass = 0; pass < 2; pass++) { const short *v = pass ? dt_yl : dt_ys; u32 c = pass ? C_ACCENT : ui_gray(70);
        for (int i = 1; i < W; i++) { int a = y + h - v[i - 1], b = y + h - v[i], lo = a < b ? a : b, hi = a < b ? b : a; g_fill(x + i, lo - (pass ? 1 : 0), pass ? 2 : 1, hi - lo + (pass ? 2 : 1), c); } }
}
static void draw_detail(void)
{
    int f = dt_film, cx = CARD_X + CARD_W / 2, x = 336; const filmspec *s = can_spec(f); char b[96], t[12];
    can_backdrop(); status_slim("Film", 1);
    g_rrect(CARD_X, CARD_Y, CARD_W, CARD_H, 18, C_CARD);
    ui_hit(CARD_X, TOP_HIT, CARD_W / 2, CARD_Y + CARD_H - TOP_HIT, HT(T_DTNAV, 0), HK_NOPRESS); ui_hit(CARD_X + CARD_W / 2, TOP_HIT, CARD_W - CARD_W / 2, CARD_Y + CARD_H - TOP_HIT, HT(T_DTNAV, 1), HK_NOPRESS);
    { int ny = CARD_Y + 236; u32 c = ui_gray(90); g_line8((CARD_X + 22) * 256, (ny - 9) * 256, (CARD_X + 14) * 256, ny * 256, 520, c); g_line8((CARD_X + 14) * 256, ny * 256, (CARD_X + 22) * 256, (ny + 9) * 256, 520, c);
      g_line8((CARD_X + CARD_W - 22) * 256, (ny - 9) * 256, (CARD_X + CARD_W - 14) * 256, ny * 256, 520, c); g_line8((CARD_X + CARD_W - 14) * 256, ny * 256, (CARD_X + CARD_W - 22) * 256, (ny + 9) * 256, 520, c); }
    g_textb_c(&F_XS, cx, CARD_Y + 26, f && f == cfg.look ? "IN CAMERA" : "ON THE SHELF", f && f == cfg.look ? C_ACCENT : C_TEXT3, 48);
    can_pose p = { cx * 256, CARD_Y + 236, 214, dt_spin.x, 256, 256, 0, 56 };
    can_shadow(cx, CARD_Y + 236, can_width(214) * 6 / 10, 8, 150); can_draw(f, &p);
    g_textb(&F_XS, CARD_X + 24, CARD_Y + 284, "TONE", C_TEXT3, 48);
    g_textb_r(&F_XS, CARD_X + CARD_W - 24, CARD_Y + 284, "VS CAMERA", ui_gray(70), 24);
    detail_curve(CARD_X + 24, CARD_Y + 296, CARD_W - 48, 64);
    upper(b, film_brand(f), sizeof b); g_textb(&F_XS, x, 92, b, C_ACCENT, 64);
    g_textb_fit(&F_LG, x, 128, film_name(f), C_TEXT, 0, 316);
    { int fon = f >= 0 && fav_film(f);
      icon_at(IC_STAR, SCR_W - 36, 114, fon ? C_ACCENT : ui_gray(72));
      ui_hit(SCR_W - 76, 80, 76, 68, HT(T_FAV, 0), 0); }
    b[0] = 0; s_cat(b, s->process); s_cat(b, tr("  ·  ISO ")); fmt_int(t, s->iso); s_cat(b, t); s_cat(b, "  ·  "); s_cat(b, f > n_looks ? "Card" : s->kind);
    g_textb_fit(&F_SM, x, 154, b, C_TEXT2, 0, 360);
    ui_wrap(&F_SM, film_desc(f), x, 178, 360, 20, C_TEXT3, 0, 2);
    g_textb(&F_XS, x, 228, "CHARACTER", C_TEXT3, 48); g_fill(x, 236, 340, 1, C_LINE);
    static const char *const nm[4] = { "Grain", "Punch", "Colour", "Warmth" }; int v[4] = { s->grain, s->punch, s->colour, s->warmth };
    int lutf = feat_film_is_lut(f);
    for (int i = 0; i < 4; i++) { int y = 262 + i * 24; g_textb(&F_MD, x, y, nm[i], C_TEXT2, 0); if (v[i]) ui_dots(x + (lutf ? 84 : 120), y - 8, 5, v[i], C_ACCENT); else g_textb(&F_SM, x + (lutf ? 84 : 120), y, lutf ? "none" : "none: black and white", C_TEXT3, 0); }
    if (lutf) {                                                          /* colour chart through the film's own table: top = original, bottom = film */
        int cx0 = x + 176, cy0 = 244; g_textb_r(&F_XS, x + 352, 228, dt_tab_ok && dt_tab_key == f * 8 + dt_var(f) ? "CHART  ·  FROM ITS LUT" : "CHART", C_TEXT3, 24);
        for (int i = 0; i < 24; i++) { int px = cx0 + (i % 6) * 29, py = cy0 + (i / 6) * 24;
            g_fill(px, py, 27, 11, dt_orig[i]); g_fill(px, py + 11, 27, 11, dt_tab_key == f * 8 + dt_var(f) ? dt_patch[i] : dt_orig[i]); }
    }
    int loaded = f && f == cfg.look;
    { int pid = pressed_id(), kf = !touch_mode;                    /* touch pass: 170 x 56 buttons, targets 176 x 84 */
      ui_button(x, 354, 170, 56, loaded ? "Unload" : (f ? "Load film" : "Use camera"), 1, kf && !dt_focus, pid == HT(T_DTBTN, 0));
      ui_button(x + 186, 354, 170, 56, "Fine-tune", 0, kf && dt_focus, pid == HT(T_DTBTN, 1));
      ui_hit(x - 6, 340, 182, 84, HT(T_DTBTN, 0), 0); ui_hit(x + 186 - 6, 340, SCR_W - (x + 180), 84, HT(T_DTBTN, 1), 0); }
    b[0] = 0; if (f > 0 && lutf) { s_cat(b, "3D LUT \""); s_cat(b, feat_film_var_name(f, dt_var(f))); s_cat(b, "\""); if (feat_film_nvar(f)) { s_cat(b, "  ·  "); fmt_int(t, feat_film_nvar(f)); s_cat(b, t); s_cat(b, tr(" variants in Fine-tune")); } }
    else if (f > 0) { s_cat(b, "NOVA look \""); s_cat(b, look_get(f)->name); s_cat(b, "\"  ·  ‹ › previous / next film"); } else s_cat(b, tr("No film: whatever Photo Style the camera is set to"));
    g_textb_fit(&F_SM, x, HINTS_Y - 12, b, C_TEXT3, 0, SCR_W - x - 20);
    if (!touch_mode) {
        static const hint hd_ft[] = { { "<>", "Film", K_RIGHT }, { "^v", "Button", K_DOWN }, { "SET", "Fine-tune", K_MENU }, { "AF", "Fav", K_AFAE }, { "Fn2", "Back", K_FN2 } };
        static const hint hd_un[] = { { "<>", "Film", K_RIGHT }, { "^v", "Button", K_DOWN }, { "SET", "Unload",    K_MENU }, { "AF", "Fav", K_AFAE }, { "Fn2", "Back", K_FN2 } };
        static const hint hd_ld[] = { { "<>", "Film", K_RIGHT }, { "^v", "Button", K_DOWN }, { "SET", "Load",      K_MENU }, { "AF", "Fav", K_AFAE }, { "Fn2", "Back", K_FN2 } };
        ui_hints(dt_focus ? hd_ft : loaded ? hd_un : hd_ld, 5);
    }
}
/* ---------------------------------------------------------------- tools that draw themselves */
static void draw_app(void)
{
    can_backdrop(); status("Tools");
    if (app_draw) app_draw(24, TOP_HIT, SCR_W - 48, HINTS_Y - TOP_HIT - 8, now);
    if (!touch_mode) { hint h[] = { { "Fn2", "Back", K_FN2 } }; ui_hints(h, 1); }
}
/* ---------------------------------------------------------------- peek: one strip, the picture stays visible
 * touch pass: an 80 px strip with 112 x 96 previous / next buttons (hold = repeat on settings), the middle returns to the
 * menu; a swipe on the strip also steps; a tap on the picture returns */
static void draw_peek(void)
{
    int y = SCR_H - 92, x0 = 16, w = SCR_W - 32, h = 80, s = stk[sp].scr, pid = pressed_id(); char lab[64], val[64]; lab[0] = val[0] = 0;
    if (s == SC_SHELF) { int f = sh_n ? sh_list[sh_target] : 0; s_cat(lab, film_brand(f)); s_cat(val, film_name(f)); }
    else if (s == SC_LUT) { int k = L.n && lr_kind[L.sel] == LR_LUT ? lr_val[L.sel] : -1; s_cat(lab, "LIVE LUT"); s_cat(val, k >= 0 ? lut_name[k] : "Off"); }
    else if (s == SC_PAGE && L.n) { upper(lab, vr[L.sel].it->label, sizeof lab); value_text(vr[L.sel].it, val); }
    else { s_cat(lab, "NOVA"); s_cat(val, cfg.look ? film_name(cfg.look) : "Camera style"); }
    int steps = s == SC_SHELF || s == SC_LUT || s == SC_PAGE;
    ui_hit(0, 0, SCR_W, SCR_H, HT(T_PEEK, 2), HK_MODAL | HK_NOPRESS);
    g_rrect(x0, y, w, h, 22, ALPHA(ui_gray(48), 236)); g_rrect(x0 + 1, y + 1, w - 2, h - 2, 21, ui_gray(20));
    if (steps) for (int d = 0; d < 2; d++) { int bx = d ? x0 + w - 104 : x0 + 8, pr = pid == HT(T_PEEK, d);
        g_rrect(bx, y + 8, 96, h - 16, 16, pr ? C_ACCENT : ui_gray(30));
        u32 c = pr ? ui_gray(14) : C_TEXT; int cx = bx + 48, cy = y + h / 2, dd = d ? 1 : -1;
        g_line8((cx - dd * 5) * 256, (cy - 12) * 256, (cx + dd * 7) * 256, cy * 256, 800, c); g_line8((cx + dd * 7) * 256, cy * 256, (cx - dd * 5) * 256, (cy + 12) * 256, 800, c);
        ui_hit(d ? SCR_W - 132 : 0, y - 16, 132, SCR_H - (y - 16), HT(T_PEEK, d), s == SC_PAGE ? HK_REPEAT : 0); }
    if (pid == HT(T_PEEK, 4)) ui_press_fill(x0 + 120, y + 6, w - 240, h - 12, 16);
    g_textb_cfit(&F_XS, 360, y + 28, lab, C_ACCENT, 48, 400);
    g_textb_cfit(&F_LG, 360, y + 60, val[0] ? val : "—", C_TEXT, 0, 420);
    ui_hit(132, y - 16, SCR_W - 264, SCR_H - (y - 16), HT(T_PEEK, 4), 0);
    if (!touch_mode) { g_textb(&F_XS, x0 + 120, y + 28, (s == SC_SHELF || s == SC_LUT) ? "TRY LIVE" : "", C_TEXT3, 24); g_textb_r(&F_XS, x0 + w - 120, y + 28, "DISP", C_TEXT3, 24); }
}
/* ---------------------------------------------------------------- sheets (fos_ui.c ui_sheet; touch pass: big options)
 * picker: a grid of 72 px chips for short lists, a scrolling list of 76 px rows for long ones; risky items ask Apply /
 * Cancel; confirm: two 300 x 64 buttons; adjust: the value large, - / + 120 x 100 (hold = repeat), a 400 px slider. */
static void sheet_frame(int y, int h, const char *title, int done_btn)
{
    ui_hit(0, 0, SCR_W, SCR_H, HT(T_SCRIM, 0), HK_MODAL | HK_NOPRESS);
    g_rrect(8, y, SCR_W - 16, h + 24, 22, ui_gray(48)); g_rrect(9, y + 1, SCR_W - 18, h + 22, 21, ui_gray(24));   /* border as two spans: cheaper than g_rframe */
    g_rrect(SCR_W / 2 - 22, y + 8, 44, 4, 2, ui_gray(60));          /* grabber */
    ui_hit(8, y, SCR_W - 16, SCR_H - y, HT(T_SCRIM, 1), HK_NOPRESS);  /* the sheet itself: a tap between targets does nothing */
    g_textb_fit(&F_LG, 32, y + 52, title, C_TEXT, 0, done_btn ? SCR_W - 220 : SCR_W - 64);
    if (done_btn) { int pid = pressed_id(); ui_button(SCR_W - 160, y + 20, 128, 48, done_btn == 2 ? "Cancel" : "Done", 0, 0, pid == HT(T_DONE, 0));
        ui_hit(SCR_W - 176, y, 168, 84, HT(T_DONE, 0), 0); }
}
static void draw_sheets(void)
{
    if (!picker && !confirm && !adj) { sheet.x = 0; sheet.v = 0; return; }
    if (sheet.x <= 200) return;
    int s12 = sheet.x >> 4, pid = pressed_id(), kf = !touch_mode;
    int h = sheet_h(), y = sheet_top_y();
    g_dim(0, 0, SCR_W, y + 22, 256 - s12 * 130 / 4096);
    if (picker) {
        const item *it = picker; int n = it->nch, pend = pick_pend >= 0;
        sheet_frame(y, h, it->label, 2);
        if (!pick_list) {
            for (int k = 0; k < n; k++) { int r = k / pick_cols, c = k % pick_cols, cx = 24 + c * (pick_chip_w + GAP), cy = y + 84 + r * (CHIP_H + GAP);
                int on = pend ? k == pick_pend : (it->val && *it->val == k);
                ui_hit(cx - GAP / 2, cy - GAP / 2, pick_chip_w + GAP, CHIP_H + GAP, HT(T_OPT, k), 0);
                if (band_vis(cy - 6, cy + CHIP_H + 6)) ui_chip(cx, cy, pick_chip_w, CHIP_H, it->choices[k], on, kf && k == pick_sel, pid == HT(T_OPT, k)); }
        } else {
            int top = y + 84, vis = pick_list_vis(), sc = sh_scroll.x >> 16;
            g_clip(8, top, SCR_W - 16, vis);
            for (int k = 0; k < n; k++) { int yy = top + k * OPT_H - sc; if (yy + OPT_H < top || yy > top + vis) continue;
                int on = pend ? k == pick_pend : (it->val && *it->val == k);
                { int y0 = yy < top ? top : yy, y1 = yy + OPT_H > top + vis ? top + vis : yy + OPT_H; if (y1 - y0 > 8) ui_hit(8, y0, SCR_W - 16, y1 - y0, HT(T_OPT, k), HK_LIST | (y1 - y0 < OPT_H ? HK_CLIPPED : 0)); }
                if (!band_vis(yy, yy + OPT_H + 1)) continue;
                if (pid == HT(T_OPT, k)) ui_press_fill(20, yy + 2, SCR_W - 40, OPT_H - 4, 14);
                if (kf && k == pick_sel) ui_row_highlight(20, SCR_W - 40, yy + 2, OPT_H - 4);
                g_ring(56 * 256, (yy + OPT_H / 2) * 256, 12 * 256, 2 * 256, on ? C_ACCENT : ui_gray(90)); if (on) g_disc(56 * 256, (yy + OPT_H / 2) * 256, 6 * 256, C_ACCENT);
                g_textb_fit(&F_ROW, 88, yy + OPT_H / 2 + 8, it->choices[k], on ? C_ACCENT : C_TEXT, 0, SCR_W - 140);
                if (k < n - 1) g_fill(88, yy + OPT_H, SCR_W - 120, 1, C_SEP); }
            g_noclip();
            ui_scrollbar(SCR_W - 20, top + 6, vis - 12, sc, vis, n * OPT_H, sh_fling != 0 || (tc.down && tc.mode == M_SHEET));
            if (n > 5) { char b[16], t[8]; b[0] = 0; fmt_int(t, pick_sel + 1); s_cat(b, t); s_cat(b, " / "); fmt_int(t, n); s_cat(b, t); g_textb_r(&F_SM, SCR_W - 190, y + 50, b, C_TEXT3, 0); }
        }
        if (pend) { int by = y + h - 84; g_fill(24, by - 6, SCR_W - 48, 1, C_SEP);
            ui_button(24, by + 8, 320, 60, "Cancel", 0, 0, pid == HT(T_CANCEL, 0)); ui_hit(16, by, 336, 84, HT(T_CANCEL, 0), 0);
            ui_button(SCR_W - 344, by + 8, 320, 60, "Apply", 1, kf, pid == HT(T_OK, 0)); ui_hit(SCR_W - 352, by, 336, 84, HT(T_OK, 0), 0); }
    } else if (confirm) {
        char t[64]; t[0] = 0; s_cat(t, tr(confirm->label)); s_cat(t, "?");
        sheet_frame(y, h, t, 0);
        ui_wrap(&F_MD, confirm->help ? confirm->help : "This cannot be undone.", 32, y + 86, SCR_W - 64, 26, C_TEXT2, 0, 2);
        int by = y + h - 92;
        ui_button(24, by + 12, 320, 64, "Cancel", 0, kf && !conf_focus, pid == HT(T_CANCEL, 0)); ui_hit(16, by, 336, 92, HT(T_CANCEL, 0), 0);
        ui_button(SCR_W - 344, by + 12, 320, 64, "Yes, go ahead", 1, kf && conf_focus, pid == HT(T_OK, 0)); ui_hit(SCR_W - 352, by, 336, 92, HT(T_OK, 0), 0);
    } else if (adj) {
        const item *it = adj; char b[40], r[40], t[12]; value_text(it, b);
        sheet_frame(y, h, it->label, 1);
        g_textb_c(&F_XL, 360, y + 128, b, C_ACCENT, 0);
        int cy = y + 178, v = it->val ? *it->val : 0, rr = it->max - it->min > 0 ? it->max - it->min : 1, k = clampi(rr < 500000 ? (v - it->min) * 4096 / rr : (v - it->min) / (rr >> 12), 0, 4096);
        int zero = it->min < 0 && it->max > 0 ? (rr < 500000 ? -it->min * 4096 / rr : -it->min / (rr >> 12)) : 0, st = it->step ? it->step : 1, ticks = (it->max - it->min) / st;
        ui_stepbtn(76, cy, 0, pid == HT(T_MINUS, 0), v > it->min); ui_hit(8, cy - 50, 136, 100, HT(T_MINUS, 0), HK_REPEAT);
        ui_stepbtn(SCR_W - 76, cy, 1, pid == HT(T_PLUS, 0), v < it->max); ui_hit(SCR_W - 144, cy - 50, 136, 100, HT(T_PLUS, 0), HK_REPEAT);
        ui_slider_big(ADJ_TRACK_X, ADJ_TRACK_W, cy, k, zero, ticks <= 20 ? ticks : 0, tc.down && tc.mode == M_SLIDER);
        ui_hit(ADJ_TRACK_X - 12, cy - 44, ADJ_TRACK_W + 24, 88, HT(T_SLIDE, 0), HK_SLIDER | HK_NOPRESS);
        r[0] = 0; fmt_int(t, it->min); s_cat(r, t); if (it->unit) s_cat(r, it->unit); g_textb(&F_SM, ADJ_TRACK_X, cy + 46, r, C_TEXT3, 0);
        r[0] = 0; fmt_int(t, it->max); s_cat(r, t); if (it->unit) s_cat(r, it->unit); g_textb_r(&F_SM, ADJ_TRACK_X + ADJ_TRACK_W, cy + 46, r, C_TEXT3, 0);
        if (!touch_mode) g_textb_c(&F_XS, 360, cy + 46, "<  >  STEP   ·   SET  DONE", C_TEXT3, 24);
    }
}
/* ---------------------------------------------------------------- test entry points (emu.py; tiny, always compiled)
 * Select a row of the current screen by its label (exact, case-insensitive, else the first containing it), so the test
 * presses SET / arrows on the row it means instead of counting rows. On the shelf: a film by look or stock name. */
static int s_eq(const char *a, const char *b) { while (*a && *b && (*a | 32) == (*b | 32)) a++, b++; return !*a && !*b; }
void menu_set_touch_mode(int on) { touch_mode = on; }
int menu_test_screen(void) { return g_open ? (stk[sp].scr | sp << 8 | compact << 12) : -1; }
int menu_test_sel(void) { return stk[sp].scr == SC_SHELF ? sh_target : L.sel; }
static const char *test_label(int i)
{
    switch (stk[sp].scr) {
    case SC_HOME: return sects[i].title;
    case SC_PAGE: return vr[i].it->type == IT_HEADER ? 0 : vr[i].it->label;
    case SC_LUT: { int k = lr_kind[i]; if (k == LR_OFF) return "Off"; if (k == LR_STRENGTH) return "Opacity"; if (k == LR_BASE) return "Input base"; if (k == LR_LUT) return lut_name[lr_val[i]]; if (k == LR_CAT) { int c = lr_val[i]; return c == -2 ? "Favourites" : c == -1 ? "On the card" : LUT_GROUP[c]; } if (k == LR_CATSET) return "Settings"; return 0; }
    default: return 0;
    }
}
int menu_test_select(const char *w)
{
    int s = stk[sp].scr;
    if (!g_open) return -1;
    if (s == SC_SHELF) {
        for (int pass = 0; pass < 2; pass++) for (int g = 0; g < SH_COUNT; g++) { if (!shelf_visible(g) || g == SH_RECENT) continue; shelf_fill(g, cfg.look);
            for (int i = 0; i < sh_n; i++) { int f = sh_list[i]; const char *n = f ? look_get(f)->name : "Camera style";
                if (pass ? (s_has(n, w) || s_has(film_name(f), w)) : (s_eq(n, w) || s_eq(film_name(f), w))) { sh_target = i; sh_pos.x = i << 16; sh_pos.v = 0; return i; } } }
        return -1;
    }
    if (s != SC_HOME && s != SC_PAGE && s != SC_LUT) return -1;
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < L.n; i++) { const char *l = test_label(i);
        if (l && (pass ? s_has(l, w) : s_eq(l, w))) { L.sel = i; list_show(i, 1); help_t0 = now; return i; } }
    return -1;
}
/* row i of the current list on screen: y of its top (for touch tests), -1 if not visible */
int menu_test_row_y(int i) { if (i < 0 || i >= L.n) return -1;
    if (stk[sp].scr == SC_HOME) { int x, y, w, h; if (i == 0) return HC_Y; tile_rect(i, &x, &y, &w, &h); return y; }   /* touch pass: home is a grid */ int y = row_y(i); return y + L.h[i] / 2 < L.top || y + L.h[i] / 2 >= L.top + L.vis ? -1 : y; }
/* ---------------------------------------------------------------- frame */
static void edge_hint(void)                                   /* the left-edge back swipe follows the finger */
{
    if (!(tc.down && tc.mode == M_EDGE)) return;
    int dx = clampi(tc.x - tc.x0, 0, 110), cx = 8 + dx / 2, cy = clampi(tc.y, 110, SCR_H - 60), a = dx * 255 / 110, go = dx > 70;
    g_disc(cx * 256, cy * 256, 28 * 256, ALPHA(go ? C_ACCENT : ui_gray(60), 80 + a * 2 / 3));
    u32 c = go ? ui_gray(14) : C_TEXT; g_line8((cx + 4) * 256, (cy - 10) * 256, (cx - 6) * 256, cy * 256, 700, c); g_line8((cx - 6) * 256, cy * 256, (cx + 4) * 256, (cy + 10) * 256, 700, c);
}
void menu_draw(void)
{
    m_last_sel = L.sel; m_last_sp = sp; m_last_n = nvr; m_last_compact = compact;   /* b31: what the last frame showed, for menu_dirty_top */
    m_last_picker = picker; m_last_pick_sel = pick_sel; m_last_pick_pend = pick_pend;
    g_noclip();
    int by0, by1; g_rows(&by0, &by1);
    ui_hits_begin(by0 == 0);                                                  /* touch pass: the first band records the targets */
    if (!g_open && s9_is_open()) { s9_draw(); ui_toast_draw(now); return; }        /* S9: */
    if (!g_open) { g_clear(0); return; }
    if (compact && !picker && !confirm && !adj) { g_clear(0); draw_peek(); ui_toast_draw(now); return; }
    int skip_bg = (picker || confirm || adj) && sheet.x > 200 && by0 >= sheet_top_y() + 22;
    if (skip_bg) {
        /* Solid sheet covers x=8..712 from sheet_top+22 to SCR_H: skip redrawing the hidden page/panel behind it */
        g_fill(0, by0, 8, by1 - by0, ui_gray(12));
        g_fill(SCR_W - 8, by0, 8, by1 - by0, ui_gray(12));
    } else {
        switch (stk[sp].scr) {
        case SC_HOME: draw_home(); break;
        case SC_PAGE: draw_page(); break;
        case SC_LUT: draw_lut(); break;
        case SC_SHELF: draw_shelf(); break;
        case SC_DETAIL: draw_detail(); break;
        case SC_APP: draw_app(); break;
        }
    }
    g_noclip();
    if (!skip_bg && tr_on) { int t = (int)(now - tr_t0); if (t < 50) g_dim(0, STATUS_H, SCR_W, SCR_H - STATUS_H, 70 + 186 * ease_out(clamp12(t, 50)) / 4096); else tr_on = 0; }
    edge_hint();
    draw_sheets();
    ui_toast_draw(now);
    if (iris_on()) { int t = (int)(now - opened_at); ui_iris(ease_out(clamp12(t, 140)), 2000 + t * 24); }
}
/* b31: while the list is gliding, the bands above it still hold the previous frame's pixels. Drawing them again is
 * pure work -- and every glyph they contain is looked up in the Chinese cache once more, which on a C4 card is what
 * actually stalls the frame. Returns the first row that may have changed (0 = the whole screen). Deliberately
 * conservative: anything that is not a bare list glide returns 0. */
int menu_prewarm(void) { int r = m_prewarm; m_prewarm = 0; return r; }
int menu_skip_hash(void)
{
    if (!g_open || compact || picker || confirm || adj || tr_on || iris_on() || s9_is_open()) return 0;
    return stk[sp].scr == SC_SHELF && !sh_loading && sh_drop.x == 0 && menu_animating();
}
int menu_dirty_top(void)
{
    if (!g_open || compact || confirm || adj || s9_is_open()) return 0;
    if (tr_on || iris_on() || ui_toast_active(now)) return 0;
    if (picker) {
        if (!pick_list || sheet.x != Q16(1) || picker != m_last_picker || sp != m_last_sp || nvr != m_last_n || compact != m_last_compact) return 0;
        if (!menu_animating()) return 0;
        return (pick_sel == m_last_pick_sel && pick_pend == m_last_pick_pend) ? (SHEET_TOP_MIN + 84) : SHEET_TOP_MIN;
    }
    if (stk[sp].scr == SC_SHELF && sp == m_last_sp && compact == m_last_compact && !sh_loading && sh_drop.x == 0 && menu_animating()) return 48;
    if (stk[sp].scr != SC_PAGE && stk[sp].scr != SC_LUT) return 0;
    if (sp != m_last_sp || nvr != m_last_n || compact != m_last_compact) return 0;
    if (!menu_animating()) return 0;
    return L.top;
}
