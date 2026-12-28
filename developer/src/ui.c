/* NOVA design system and shared widgets: ports of the M-Film film OS (fos_ui.c, fos_pages.c) to NOVA's renderer. */
#include "ui.h"
#include "i18n.h"
#include "can.h"
#include "filmdb.h"
#include "menu.h"
u32 C_BG, C_PANEL, C_PANEL_HI, C_LINE, C_TEXT, C_TEXT2, C_TEXT3, C_ACCENT, C_ACCENT2, C_RED, C_CARD, C_ROW, C_SEP, C_KEY, C_DOTOFF;
u32 ui_gray(int l) { return can_ramp(R_GRAY, l); }
static u32 mixc(u32 a, u32 b, int f) { u32 r = 0; for (int s = 0; s < 24; s += 8) { int ca = (a >> s) & 255, cb = (b >> s) & 255; r |= (u32)(ca + (cb - ca) * f / 256) << s; } return r | 0xff000000u; }
void ui_theme(u32 acc)
{
    if ((acc & 0xffffff) == 0xffc400 || !acc) { C_ACCENT = can_ramp(R_AMBER, 186); C_ACCENT2 = can_ramp(R_AMBER, 120); }
    else { C_ACCENT = acc | 0xff000000u; C_ACCENT2 = mixc(can_ramp(R_GRAY, 6), acc, 165); }
}
void ui_init(void)
{
    C_BG = ui_gray(11); C_PANEL = ui_gray(21); C_PANEL_HI = ui_gray(32); C_LINE = ui_gray(40); C_TEXT = ui_gray(240); C_TEXT2 = ui_gray(170); C_TEXT3 = ui_gray(112);
    C_RED = can_ramp(R_RED, 150); C_CARD = ui_gray(15); C_ROW = ui_gray(27); C_SEP = ui_gray(22); C_KEY = ui_gray(90); C_DOTOFF = ui_gray(46);
    ui_theme(0);
}
u32 ui_bg_alpha(void) { u32 a = T.bg >> 24; return a < 140 ? 140 : a; }
/* ---- animation (fos_ui.c, in fixed point) ---- */
int spring_step(spring *s, int target, int dt, int hz100, int zeta100)
{
    int w = 6434 * hz100 / 100;                             /* 2 pi hz, 1/1024 */
    long long w2 = (long long)w * w; int dmp = 2 * zeta100 * w / 100;   /* 1/2^20, 1/1024 */
    /* A long list asks for jumps of tens of thousands of 16.16 px: the integrator's int velocity cannot carry that
     * (the acceleration term alone overflows), and the spring used to stop half way and stay there. Anything past
     * 2,048 px starts from there instead: the cut is invisible at that speed, and no other spring is ever this far. */
    if ((long long)target - s->x > (1 << 27)) { s->x = target - (1 << 27); s->v = 0; }
    else if ((long long)target - s->x < -(1 << 27)) { s->x = target + (1 << 27); s->v = 0; }
    while (dt > 0) {
        int h = dt > 8 ? 8 : dt, hk = h * 65536 / 1000;      /* step in seconds, 1/65536 */
        long long a = ((w2 * (long long)(target - s->x)) >> 20) - (((long long)dmp * s->v) >> 10);
        long long dv = (a * hk) >> 16;
        if (dv > (1 << 30)) dv = 1 << 30; else if (dv < -(1 << 30)) dv = -(1 << 30);
        s->v += (int)dv;
        s->x += (int)(((long long)s->v * hk) >> 16);
        dt -= 8;
    }
    int d = target - s->x;
    if (d < 100 && d > -100 && s->v < 1300 && s->v > -1300) { s->x = target; s->v = 0; return 0; }
    return 1;
}
int clamp12(int num, int den) { if (den <= 0) return 4096; if (num <= 0) return 0; if (num >= den) return 4096; if (num < 500000) return num * 4096 / den; return num / (den >> 12 ? den >> 12 : 1); }
int ease_out(int t) { if (t <= 0) return 0; if (t >= 4096) return 4096; int u = 4096 - t; return 4096 - (((u * u) >> 12) * u >> 12); }
int ease_in_out(int t)
{
    if (t <= 0) return 0; if (t >= 4096) return 4096;
    if (t < 2048) return ((4 * ((t * t) >> 12)) * t) >> 12;
    int u = 8192 - 2 * t; return 4096 - (((((u * u) >> 12) * u) >> 12) >> 1);
}
/* ---- status bar ---- */
void ui_wordmark(int x, int cy)
{
    for (int i = 0; i < 6; i++) {
        int a = i * 65536 / 6 + 3000, b = a + 65536 / 6;
        g_line8(x * 256 + g_cos(a) * 7 / 16, cy * 256 + g_sin(a) * 7 / 16, x * 256 + g_cos(b) * 7 / 16, cy * 256 + g_sin(b) * 7 / 16, 400, C_ACCENT);
    }
}
static int battery(int rx, int y)
{
    int bars = p_battery_bars(); if (bars < 0) return 0;
    int pct = bars >= 3 ? 100 : bars * 33; u32 c = pct <= 10 ? C_RED : pct <= 33 ? C_ACCENT : C_TEXT2; int x = rx - 25;
    g_rframe(x, y, 22, 12, 3, 1, ui_gray(120)); g_fill(x + 22, y + 4, 2, 4, ui_gray(120));
    int w = pct <= 0 ? 0 : 2 + pct * 16 / 100; if (w) g_rrect(x + 2, y + 2, w, 8, 1, c);
    return 25 + 16;
}
void ui_status_bar(const char *title, int back, int close, const char *pill, int pill_red)
{
    int y = 24, x0 = 26;
    if (back) { g_rrect(8, 5, 40, 26, 13, C_PANEL); ui_chev(26, 18, 2, C_TEXT2); x0 = 70; }
    ui_wordmark(x0, 18);
    int x = g_textb(&F_XS, x0 + 16, y, "NOVA", C_TEXT2, 40) + x0 + 16;
    if (title && *title) { g_fill(x + 12, 12, 1, 14, C_LINE); g_textb(&F_XS, x + 25, y, title, C_TEXT3, 40); }
    char clock[24]; clock[0] = 0; p_state_text(5, clock);
    int rx = SCR_W - 24;
    if (close) { g_rrect(rx - 34, 5, 34, 26, 13, C_PANEL);
        g_line8((rx - 22) * 256, 13 * 256, (rx - 12) * 256, 23 * 256, 420, C_TEXT2); g_line8((rx - 12) * 256, 13 * 256, (rx - 22) * 256, 23 * 256, 420, C_TEXT2); rx -= 50; }
    rx -= battery(rx, y - 12);
    if (clock[0]) rx -= g_textb_r(&F_MDB, rx, y + 1, clock, C_TEXT, 0) + 18;
    if (pill && *pill) {
        int w = g_textb_w(&F_XS, pill, 16); if (w > 220) w = 220;
        g_rrect(rx - w - 24, 9, w + 24, 20, 10, C_PANEL);
        g_disc((rx - w - 14) * 256, 19 * 256, 3 * 256, pill_red ? C_RED : C_ACCENT);
        g_textb_fit(&F_XS, rx - w - 6, y - 1, pill, C_TEXT2, 16, 220);
    }
}
/* ---- keycaps and hints ---- */
int ui_keycap_w(const char *k) { int a = k[0] == '<' || k[0] == '^' || k[0] == '>' || k[0] == 'v'; if (a && (!k[1] || k[1] == '>' || k[1] == 'v')) return k[1] ? 34 : 22; return g_textb_w(&F_XS, k, 16) + 14; }
int ui_keycap(int x, int base, const char *k)
{
    int w = ui_keycap_w(k);
    g_rframe(x, base - 15, w, 20, 6, 1, C_KEY);
    int arrow = (k[0] == '<' || k[0] == '^' || k[0] == '>' || k[0] == 'v') && (!k[1] || k[1] == '>' || k[1] == 'v');
    if (arrow) {
        int vert = k[0] == '^' || k[0] == 'v', d0 = k[0] == '<' ? 2 : k[0] == '>' ? 0 : k[0] == '^' ? 3 : 1;
        if (k[1]) { g_tri(x + 11, base - 5, 7, vert ? 3 : 2, C_TEXT2); g_tri(x + 23, base - 5, 7, vert ? 1 : 0, C_TEXT2); }
        else g_tri(x + 11, base - 5, 7, d0, C_TEXT2);
        return w;
    }
    g_textb(&F_XS, x + 7, base - 1, k, C_TEXT2, 16);
    return w;
}
static struct { int x0, x1; u32 bits; } hit[8]; static int nhit;
void ui_hints(const hint *h, int n)
{
    int base = HINTS_Y + 23, need = 0;
    for (int i = 0; i < n; i++) need += ui_keycap_w(h[i].key) + 8 + g_textb_w(&F_SM, h[i].label, 0);
    int gap = 22, room = SCR_W - 48 - need; if (n > 1 && room < gap * (n - 1)) gap = room / (n - 1); if (gap < 8) gap = 8;
    int x = 24; nhit = 0;
    for (int i = 0; i < n && i < 8; i++) {
        int x0 = x; x += ui_keycap(x, base, h[i].key) + 8;
        x += g_textb(&F_SM, x, base - 1, h[i].label, C_TEXT3, 0);
        hit[nhit].x0 = x0 - gap / 2; hit[nhit].x1 = x + gap / 2; hit[nhit].bits = h[i].bits; nhit++; x += gap;
    }
}
int ui_hint_hit(int x, int y, u32 *bits)
{
    if (y < HINTS_Y - 6) return 0;
    for (int i = 0; i < nhit; i++) if (x >= hit[i].x0 && x < hit[i].x1 && hit[i].bits) { *bits = hit[i].bits; return 1; }
    return 0;
}
void ui_dots(int x, int y, int n, int filled, u32 on) { for (int i = 0; i < n; i++) g_rrect(x + i * 13, y, 10, 4, 2, i < filled ? on : C_DOTOFF); }
void ui_row_highlight(int x, int w, int y, int h) { g_rrect(x, y, w, h, 12, C_ROW); g_rrect(x, y + 10, 3, h - 20, 1, C_ACCENT); }
void ui_chev(int x, int cy, int dir, u32 c) { g_tri(x, cy, 8, dir, c); }
void ui_toggle(int rx, int cy, int k)
{
    int w = 44, h = 24, x = rx - w, y = cy - h / 2;
    u32 on = can_ramp(R_AMBER, 40 + k * 146 / 4096), off = ui_gray(40 + (4096 - k) * 12 / 4096);
    if ((C_ACCENT & 0xffffff) != (can_ramp(R_AMBER, 186) & 0xffffff)) on = mixc(ui_gray(30), C_ACCENT, 60 + k * 196 / 4096);
    g_rrect(x, y, w, h, h / 2, k > 2048 ? on : off);
    g_disc((x + 12 + k * (w - 24) / 4096) * 256, cy * 256, 9 * 256, ui_gray(244));
}
void ui_slider(int x0, int w, int cy, int k, int zero, int ticks, int selected)
{
    g_fill(x0, cy, w, 2, ui_gray(40));
    if (ticks > 0) for (int i = 0; i <= ticks; i++) { int x = x0 + i * w / ticks, big = zero > 0 && x == x0 + zero * w / 4096; g_fill(x, cy - (big ? 6 : 3), 1, big ? 13 : 7, ui_gray(big ? 120 : 60)); }
    int kx = x0 + k * w / 4096, mid = x0 + zero * w / 4096;
    if (kx != mid) g_fill(kx < mid ? kx : mid, cy, kx < mid ? mid - kx : kx - mid, 2, selected ? C_ACCENT : C_ACCENT2);
    g_disc(kx * 256 + 128, cy * 256 + 128, 8 * 256, selected ? ui_gray(244) : ui_gray(170));
}
/* ---- the film OS's own line icons (fos_ui.c ui_icon), plus LUT and info ---- */
void ui_icon(int kind, int cx, int cy, u32 c)
{
    int X = cx * 256, Y = cy * 256, w = 2 * 256;
    switch (kind) {
    case ICON_FILM: g_rframe(cx - 8, cy - 10, 13, 21, 3, 2, c); g_fill(cx - 5, cy - 13, 7, 3, c); g_rrect(cx + 5, cy - 4, 8, 9, 1, c); break;
    case ICON_ROLL: g_rframe(cx - 12, cy - 9, 24, 18, 2, 2, c); for (int i = 0; i < 4; i++) { g_fill(cx - 9 + i * 6, cy - 7, 3, 2, c); g_fill(cx - 9 + i * 6, cy + 5, 3, 2, c); } g_fill(cx - 1, cy - 4, 2, 8, c); break;
    case ICON_FINDER: g_rframe(cx - 12, cy - 9, 24, 18, 2, 2, c); g_ring(X, Y, 5 * 256, w, c); g_line8(X - 5 * 256, Y, X + 5 * 256, Y, 300, c); break;
    case ICON_LENS: for (int i = 0; i < 6; i++) { int t = i * 65536 / 6 + 4000;
        g_line8(X + g_cos(t) * 11 / 16, Y + g_sin(t) * 11 / 16, X + g_cos(t + 65536 / 6) * 11 / 16, Y + g_sin(t + 65536 / 6) * 11 / 16, w, c);
        g_line8(X + g_cos(t) * 11 / 16, Y + g_sin(t) * 11 / 16, X + g_cos(t + 65536 / 3) * 5 / 16, Y + g_sin(t + 65536 / 3) * 5 / 16, 350, c); } break;
    case ICON_PRINTS: g_fill(cx - 13, cy - 11, 2, 14, c); g_fill(cx - 13, cy - 11, 18, 2, c); g_rframe(cx - 8, cy - 6, 21, 16, 2, 2, c); g_tri(cx + 1, cy + 5, 7, 3, c); g_disc((cx + 8) * 256, (cy - 1) * 256, 2 * 256, c); break;
    case ICON_SYSTEM: g_ring(X, Y, 7 * 256, 3 * 256, c); for (int i = 0; i < 8; i++) { int t = i * 65536 / 8; g_line8(X + g_cos(t) * 8 / 16, Y + g_sin(t) * 8 / 16, X + g_cos(t) * 12 / 16, Y + g_sin(t) * 12 / 16, 3 * 256, c); } break;
    case ICON_LUT:      /* a 3D table: a cube in outline with its lattice */
        { int s = 9, d = 5; g_rframe(cx - s - 2, cy - s + 3, 2 * s, 2 * s, 2, 2, c);
          g_line8((cx - s - 1) * 256, (cy - s + 4) * 256, (cx - s - 1 + d) * 256, (cy - s + 4 - d) * 256, 450, c);
          g_line8((cx + s - 3) * 256, (cy - s + 4) * 256, (cx + s - 3 + d) * 256, (cy - s + 4 - d) * 256, 450, c);
          g_line8((cx + s - 3) * 256, (cy + s + 2) * 256, (cx + s - 3 + d) * 256, (cy + s + 2 - d) * 256, 450, c);
          g_line8((cx - s - 1 + d) * 256, (cy - s - 1) * 256, (cx + s - 3 + d) * 256, (cy - s - 1) * 256, 450, c);
          g_line8((cx + s + 2) * 256, (cy - s - 1) * 256, (cx + s + 2) * 256, (cy + s - 3) * 256, 450, c);
          g_fill(cx - 2, cy - s + 4, 1, 2 * s - 2, c); g_fill(cx - s - 1, cy + 3, 2 * s - 2, 1, c); } break;
    case ICON_INFO: g_ring(X, Y, 10 * 256, 2 * 256, c); g_fill(cx - 1, cy - 2, 2, 8, c); g_disc(X, Y - 5 * 256, 300, c); break;
    }
}
/* word-wrapped text, y = first baseline; returns the lines used */
int ui_wrap(const font *f, const char *s, int x, int y, int w, int lh, u32 c, int centre, int maxlines)
{
    char line[96]; int n = 0, lines = 0;
    if (!s) return 0;
    { int r0, r1; if (g_rows(&r0, &r1) && (y + maxlines * lh < r0 || y - lh > r1)) return 0; }   /* b30: whole block outside this band */
    s = tr(s);                                                          /* phase 4: wrap the translation, not the English */
    while (*s && lines < maxlines) {
        const char *e = s; while (*e && *e != ' ') e++;
        char t[96]; int k = 0; for (int i = 0; i < n; i++) t[k++] = line[i]; if (n && k < 94) t[k++] = ' '; for (int i = 0; i < (int)(e - s) && k < 94; i++) t[k++] = s[i]; t[k] = 0;
        if (n && g_textb_w(f, t, 0) > w) {
            line[n] = 0;
            if (lines == maxlines - 1) { for (int i = 0; i < k && i < 94; i++) line[i] = t[i]; line[k] = 0; if (centre) g_textb_cfit(f, x + w / 2, y + lines * lh, line, c, 0, w); else g_textb_fit(f, x, y + lines * lh, line, c, 0, w); return lines + 1; }
            if (centre) g_textb_c(f, x + w / 2, y + lines * lh, line, c, 0); else g_textb(f, x, y + lines * lh, line, c, 0);
            lines++; n = 0; continue;
        }
        for (int i = 0; i < k; i++) line[i] = t[i]; n = k; s = *e ? e + 1 : e;
    }
    if (n && lines < maxlines) { line[n] = 0; if (centre) g_textb_cfit(f, x + w / 2, y + lines * lh, line, c, 0, w); else g_textb_fit(f, x, y + lines * lh, line, c, 0, w); lines++; }
    return lines;
}
void ui_caption(int cx, int y, const char *s, int maxw)
{
    char b[64]; g_upper(b, s, sizeof b);
    int tr = 48; while (tr > 0 && g_textb_w(&F_XS, b, tr) > maxw) tr -= 8;
    g_textb_cfit(&F_XS, cx, y, b, C_TEXT3, tr, maxw);
}
void ui_pill_button(int x, int y, int w, int h, const char *label, int primary, int focused)
{
    if (primary) g_rrect(x, y, w, h, h / 2, C_ACCENT); else { g_rrect(x, y, w, h, h / 2, C_PANEL_HI); g_rframe(x, y, w, h, h / 2, 1, C_LINE); }
    if (focused) g_rframe(x - 3, y - 3, w + 6, h + 6, h / 2 + 3, 2, primary ? ui_gray(240) : C_ACCENT);
    g_textb_c(&F_MDB, x + w / 2, y + h / 2 + 7, label, primary ? ui_gray(14) : C_TEXT, 0);
}
/* ---- toast (fos_ui.c toast_draw) ---- */
static char toast[80]; static u32 toast_t0, toast_len;
void ui_toast_show(const char *m, u32 ms, u32 now) { int i = 0; while (m[i] && i < 78) { toast[i] = m[i]; i++; } toast[i] = 0; toast_t0 = now; toast_len = ms < 900 ? 900 : ms; }
int ui_toast_active(u32 now) { return toast[0] && now - toast_t0 < toast_len; }
int ui_toast_draw(u32 now)
{
    if (!toast[0]) return 0;
    u32 t = now - toast_t0; if (t >= toast_len) return 0;
    int in = ease_out(clamp12((int)t, 180)), out = clamp12((int)(toast_len - t), 300), k = in * out >> 12, a = k * 255 >> 12;
    int w = g_textb_w(&F_MD, toast, 0) + 48, y = HINTS_Y - 54 + (4096 - in) * 10 / 4096;    /* touch pass: 20 px text, 44 px pill */
    if (w > SCR_W - 32) w = SCR_W - 32;
    g_rrect(360 - w / 2, y, w, 44, 22, ALPHA(ui_gray(34), a)); g_rframe(360 - w / 2, y, w, 44, 22, 1, ALPHA(ui_gray(58), a));
    g_textb_cfit(&F_MD, 360, y + 29, toast, ALPHA(C_TEXT, a), 0, w - 32);
    return 1;
}
/* ---- the shutter (fos_ui.c blades / ui_iris) ---- */
#define BLADES 7
void ui_iris(int open, int angle)
{
    if (open >= 4096) return;
    int cx8 = 360 * 256, cy8 = 240 * 256, r = 450 * open / 4096, reach = 1400, shade0 = 20;
    int vx[BLADES], vy[BLADES], dx[BLADES], dy[BLADES];
    for (int k = 0; k < BLADES; k++) { int a = angle + k * 65536 / BLADES; vx[k] = cx8 + g_cos(a) * r / 16; vy[k] = cy8 + g_sin(a) * r / 16; }
    for (int k = 0; k < BLADES; k++) {
        int j = (k + 1) % BLADES, ex = (vx[j] - vx[k]) >> 8, ey = (vy[j] - vy[k]) >> 8, len = g_isqrt((u32)(ex * ex + ey * ey));
        if (!len) { int a = angle + k * 65536 / BLADES + 65536 / 4 + 65536 / (2 * BLADES); dx[k] = g_cos(a); dy[k] = g_sin(a); }
        else { dx[k] = ex * 4096 / len; dy[k] = ey * 4096 / len; }
    }
    for (int k = 0; k < BLADES; k++) {
        int p = (k + BLADES - 1) % BLADES;
        int pts[6] = { vx[k], vy[k], vx[k] + dx[k] * reach / 16, vy[k] + dy[k] * reach / 16, vx[k] + dx[p] * reach / 16, vy[k] + dy[p] * reach / 16 };
        g_convex(pts, 3, can_ramp(R_METAL, shade0 + (k * 37 % 7) * 2));
    }
    for (int k = 0; k < BLADES; k++) {
        int j = (k + 1) % BLADES, p = (k + BLADES - 1) % BLADES, sl = reach < 2 * r + 60 ? reach : 2 * r + 60;
        if (r > 2) g_line8(vx[k], vy[k], vx[j], vy[j], 384, can_ramp(R_METAL, shade0 + 72));
        g_line8(vx[k], vy[k], vx[k] + dx[p] * sl / 16, vy[k] + dy[p] * sl / 16, 300, can_ramp(R_METAL, shade0 / 3));
    }
}

/* ==== touch pass (night 4): touch targets and touch-sized widgets ==== */
#define UI_HITS 112
static uihit hits[UI_HITS]; static int nhits, hit_rec;
void ui_hits_begin(int rec) { hit_rec = rec; if (rec) nhits = 0; }
void ui_hit(int x, int y, int w, int h, int id, int kind)
{
    if (!hit_rec || nhits >= UI_HITS) return;
    if (x < 0) { w += x; x = 0; } if (y < 0) { h += y; y = 0; } if (x + w > SCR_W) w = SCR_W - x; if (y + h > SCR_H) h = SCR_H - y;
    if (w <= 0 || h <= 0) return;
    uihit *t = &hits[nhits++]; t->x = (short)x; t->y = (short)y; t->w = (short)w; t->h = (short)h; t->id = id; t->kind = (unsigned short)kind;
}
int ui_hit_count(void) { return nhits; }
const uihit *ui_hit_get(int i) { return i >= 0 && i < nhits ? &hits[i] : 0; }
int ui_hit_rect(int id, int *x, int *y, int *w, int *h)
{
    for (int i = nhits - 1; i >= 0; i--) if (hits[i].id == id) { *x = hits[i].x; *y = hits[i].y; *w = hits[i].w; *h = hits[i].h; return 1; }
    return 0;
}
/* topmost target containing the point; otherwise the nearest one within slop (never through a modal layer) */
int ui_hit_find(int x, int y, int slop, int *kind)
{
    int best = -1, bd = slop * slop + 1, stop = 0;
    for (int i = nhits - 1; i >= 0; i--) if (hits[i].kind & HK_MODAL) { stop = i; break; }
    for (int i = nhits - 1; i >= stop; i--) { const uihit *t = &hits[i];
        if (x >= t->x && x < t->x + t->w && y >= t->y && y < t->y + t->h) { if (kind) *kind = t->kind; return t->id; } }
    for (int i = nhits - 1; i >= stop; i--) { const uihit *t = &hits[i]; if (t->kind & HK_MODAL) continue;
        int dx = x < t->x ? t->x - x : x >= t->x + t->w ? x - (t->x + t->w - 1) : 0, dy = y < t->y ? t->y - y : y >= t->y + t->h ? y - (t->y + t->h - 1) : 0, d = dx * dx + dy * dy;
        if (d < bd) { bd = d; best = i; } }
    if (best < 0) return -1;
    if (kind) *kind = hits[best].kind; return hits[best].id;
}
/* a filled shape with a 1 px border as two filled spans (g_rframe walks every pixel of the shape: ~5x dearer per frame) */
static void rrect_bordered(int x, int y, int w, int h, int r, u32 fill, u32 border) { g_rrect(x, y, w, h, r, border); g_rrect(x + 1, y + 1, w - 2, h - 2, r > 1 ? r - 1 : 0, fill); }
void ui_press_fill(int x, int y, int w, int h, int r) { g_rrect(x, y, w, h, r, ALPHA(ui_gray(200), 40)); }
static void glyph_x(int cx, int cy, int r, u32 c) { g_line8((cx - r) * 256, (cy - r) * 256, (cx + r) * 256, (cy + r) * 256, 640, c); g_line8((cx + r) * 256, (cy - r) * 256, (cx - r) * 256, (cy + r) * 256, 640, c); }
static void glyph_chev(int cx, int cy, int r, int left, u32 c)
{
    int d = left ? 1 : -1; g_line8((cx + d * r / 2) * 256, (cy - r) * 256, (cx - d * r / 2) * 256, cy * 256, 680, c); g_line8((cx - d * r / 2) * 256, cy * 256, (cx + d * r / 2) * 256, (cy + r) * 256, 680, c);
}
/* the top bar: [< Back]  Title ............  pill  clock  battery  [eye] [x].  Targets are 120 x 84 (back), 106 x 84 (peek,
 * close), the visible buttons 92 / 56 x 44.  slim = the shelf / detail look (small caps title, 36 px art row) */
void ui_topbar(const char *title, int back, int slim, const char *pill, int pressed_id, int peek)
{
    int by = slim ? 4 : 10, bh = slim ? 40 : 44, x0 = 24;
    if (back) {
        int tw = g_textb_w(&F_MDB, "Back", 0), w = 96; if (tw > 40) w = tw + 56; if (w > 150) w = 150;   /* phase 4: a longer translation widens the pill */
        g_rrect(12, by, w, bh, bh / 2, pressed_id == UI_BACK ? C_PANEL_HI : C_PANEL);
        glyph_chev(34, by + bh / 2, 8, 1, C_TEXT); g_textb_fit(&F_MDB, 48, by + bh / 2 + 7, "Back", C_TEXT, 0, w - 44);
        ui_hit(0, 0, w + 16, TOP_HIT, UI_BACK, 0); x0 = w + 28;
    }
    if (slim) { ui_wordmark(x0 + 4, by + bh / 2); int x = g_textb(&F_XS, x0 + 20, by + bh / 2 + 6, "NOVA", C_TEXT2, 40) + x0 + 20;
        if (title && *title) { g_fill(x + 12, by + bh / 2 - 7, 1, 14, C_LINE); g_textb(&F_XS, x + 25, by + bh / 2 + 6, title, C_TEXT3, 40); } }
    else if (title && *title) { if (!back) { ui_wordmark(x0 + 2, by + bh / 2); x0 += 22; } g_textb_fit(&F_LG, x0, by + bh / 2 + 10, title, C_TEXT, 0, 424 - x0); }
    int rx = SCR_W - 12, cw = 56;
    g_rrect(rx - cw, by, cw, bh, bh / 2, pressed_id == UI_CLOSE ? C_PANEL_HI : C_PANEL); glyph_x(rx - cw / 2, by + bh / 2, 8, C_TEXT);
    ui_hit(SCR_W - 106, 0, 106, TOP_HIT, UI_CLOSE, 0); rx -= cw + 50;
    if (peek) {
        g_rrect(rx - cw, by, cw, bh, bh / 2, pressed_id == UI_PEEK ? C_PANEL_HI : C_PANEL); g_icon(icons_M, IC_VISIBILITY, rx - cw / 2 - 14, by + bh / 2 - 14, C_TEXT);
        ui_hit(SCR_W - 224, 0, 106, TOP_HIT, UI_PEEK, 0); rx -= cw + 18;
    }
    char clock[24]; clock[0] = 0; p_state_text(5, clock);
    { int bars = p_battery_bars(); if (bars >= 0) { int pct = bars >= 3 ? 100 : bars * 33, x = rx - 25, y = by + bh / 2 - 6; u32 c = pct <= 10 ? C_RED : pct <= 33 ? C_ACCENT : C_TEXT2;
        g_rframe(x, y, 22, 12, 3, 1, ui_gray(120)); g_fill(x + 22, y + 4, 2, 4, ui_gray(120)); int w = pct <= 0 ? 0 : 2 + pct * 16 / 100; if (w) g_rrect(x + 2, y + 2, w, 8, 1, c); rx -= 25 + 12; } }
    if (clock[0]) rx -= g_textb_r(&F_MDB, rx, by + bh / 2 + 7, clock, C_TEXT2, 0) + 14;
    if (pill && *pill && !slim) {
        int lim = rx - (back ? 124 : 24) - (title ? g_textb_w(&F_LG, title, 0) : 0) - 60, w = g_textb_w(&F_XS, pill, 16); if (w > lim) w = lim;
        if (w > 40) { g_rrect(rx - w - 24, by + bh / 2 - 11, w + 24, 22, 11, C_PANEL); g_disc((rx - w - 14) * 256, (by + bh / 2) * 256, 3 * 256, C_ACCENT);
            g_textb_fit(&F_XS, rx - w - 6, by + bh / 2 + 5, pill, C_TEXT2, 16, w); }
    } else if (pill && *pill && slim) {
        int w = g_textb_w(&F_XS, pill, 16); if (w > 180) w = 180;
        g_rrect(rx - w - 24, by + bh / 2 - 10, w + 24, 20, 10, C_PANEL); g_disc((rx - w - 14) * 256, (by + bh / 2) * 256, 3 * 256, C_ACCENT);
        g_textb_fit(&F_XS, rx - w - 6, by + bh / 2 + 5, pill, C_TEXT2, 16, 180);
    }
}
void ui_button(int x, int y, int w, int h, const char *label, int primary, int focused, int pressed)
{
    u32 bg = primary ? (pressed ? can_ramp(R_AMBER, 150) : C_ACCENT) : (pressed ? ui_gray(44) : C_PANEL_HI);
    if (primary) g_rrect(x, y, w, h, h / 2, bg); else rrect_bordered(x, y, w, h, h / 2, bg, C_LINE);
    if (focused) g_rframe(x - 4, y - 4, w + 8, h + 8, h / 2 + 4, 2, primary ? ui_gray(240) : C_ACCENT);
    g_textb_cfit(&F_MDB, x + w / 2, y + h / 2 + 7, label, primary ? ui_gray(14) : C_TEXT, 0, w - 24);
}
void ui_chip(int x, int y, int w, int h, const char *label, int on, int focused, int pressed)
{
    u32 bg = on ? C_ACCENT : pressed ? ui_gray(44) : ui_gray(27);
    if (on) g_rrect(x, y, w, h, 16, bg); else rrect_bordered(x, y, w, h, 16, bg, ui_gray(46));
    if (focused) g_rframe(x - 4, y - 4, w + 8, h + 8, 20, 2, on ? ui_gray(240) : C_ACCENT);
    int tx = x + w / 2;
    if (on) { int tw = g_textb_w(&F_MDB, label, 0); if (tw > w - 56) tw = w - 56; tx += 12; int cx = tx - tw / 2 - 16, cy = y + h / 2;
        g_line8((cx - 6) * 256, cy * 256, (cx - 1) * 256, (cy + 5) * 256, 560, ui_gray(14)); g_line8((cx - 1) * 256, (cy + 5) * 256, (cx + 7) * 256, (cy - 5) * 256, 560, ui_gray(14)); }
    g_textb_cfit(&F_MDB, tx, y + h / 2 + 7, label, on ? ui_gray(14) : C_TEXT, 0, w - (on ? 56 : 24));
}
void ui_switch(int rx, int cy, int k)
{
    int w = 64, h = 36, x = rx - w, y = cy - h / 2;
    u32 on = can_ramp(R_AMBER, 40 + k * 146 / 4096), off = ui_gray(40 + (4096 - k) * 12 / 4096);
    if ((C_ACCENT & 0xffffff) != (can_ramp(R_AMBER, 186) & 0xffffff)) on = mixc(ui_gray(30), C_ACCENT, 60 + k * 196 / 4096);
    g_rrect(x, y, w, h, h / 2, k > 2048 ? on : off);
    g_disc((x + 18 + k * (w - 36) / 4096) * 256, cy * 256, 14 * 256, ui_gray(244));
}
void ui_stepbtn(int cx, int cy, int plus, int pressed, int enabled)
{
    u32 bg = pressed ? C_ACCENT : ui_gray(30), fg = pressed ? ui_gray(14) : enabled ? C_TEXT : ui_gray(70);
    g_disc(cx * 256, cy * 256, 32 * 256, bg); if (!pressed) g_ring(cx * 256, cy * 256, 32 * 256, 256, ui_gray(52));
    g_rrect(cx - 11, cy - 2, 22, 4, 2, fg); if (plus) g_rrect(cx - 2, cy - 11, 4, 22, 2, fg);
}
void ui_slider_big(int x0, int w, int cy, int k, int zero, int ticks, int active)
{
    g_rrect(x0, cy - 3, w, 6, 3, ui_gray(40));
    if (ticks > 0 && ticks <= 20) for (int i = 0; i <= ticks; i++) { int x = x0 + i * w / ticks, big = zero > 0 && x == x0 + zero * w / 4096; g_fill(x, cy + 8, 1, big ? 10 : 6, ui_gray(big ? 120 : 64)); }
    int kx = x0 + k * w / 4096, mid = x0 + zero * w / 4096;
    if (kx != mid) g_rrect(kx < mid ? kx : mid, cy - 3, kx < mid ? mid - kx : kx - mid, 6, 3, C_ACCENT);
    g_disc(kx * 256 + 128, cy * 256 + 128, (active ? 18 : 15) * 256, ui_gray(244));
    if (active) g_ring(kx * 256 + 128, cy * 256 + 128, 18 * 256, 2 * 256, C_ACCENT);
}
void ui_bubble(int cx, int bottom, const char *s)
{
    int w = g_textb_w(&F_LG, s, 0) + 28, h = 42, x = cx - w / 2; if (x < 4) x = 4; if (x + w > SCR_W - 4) x = SCR_W - 4 - w;
    g_rrect(x, bottom - h - 8, w, h, 12, C_ACCENT); g_tri(cx < x + 12 ? x + 12 : cx > x + w - 12 ? x + w - 12 : cx, bottom - 6, 8, 1, C_ACCENT);
    g_textb_c(&F_LG, x + w / 2, bottom - 8 - 11, s, ui_gray(14), 0);
}
void ui_scrollbar(int x, int y, int h, int pos, int vis, int total, int active)
{
    if (total <= vis || h <= 0) return;
    int th = h * vis / total; if (th < 36) th = 36; int ty = y + (h - th) * (pos < 0 ? 0 : pos > total - vis ? total - vis : pos) / (total - vis);
    if (pos < 0) { th += pos; ty = y; } else if (pos > total - vis) th -= pos - (total - vis);   /* rubber band squeezes the thumb */
    if (th < 12) th = 12; if (ty + th > y + h) ty = y + h - th;
    g_rrect(x, y, 4, h, 2, ui_gray(20)); g_rrect(x, ty, 4, th, 2, active ? C_ACCENT2 : ui_gray(70));
}
