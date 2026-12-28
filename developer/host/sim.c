/* PC simulator for the NOVA menu: same sources as the camera build, platform layer stubbed. Writes PPM screenshots.
 * usage: sim <outdir> <script>   script = keys separated by spaces: U D L R S(et) B(ack) H(alf) X(dial) P(DISP) w(ait frames) !name (save screenshot
 * after 12 frames) @name (save now) b<n> (n frames) Q (until nothing moves) K<hex> (any key mask) t<x>,<y> (tap) d<x0>,<y0>,<x1>,<y1>[,<ms>] (drag)
 * %<n> (time n full frames, prints ms per frame)
 * touch pass: #1 / #0 draw the registered touch targets on saved screenshots (green >= 106 x 84, amber >= 60, red below) and
 * print the small ones; M1 / M0 touch / key input mode; h<x>,<y>,<ms> press and hold; p<x>,<y> press, u<x>,<y> release,
 * v<x>,<y> move (with frames in between, for scripted gestures)
 * S9 menu (pass eveS9UI): E1/E0 option on/off, V1/V0 guide line, i / e Italian / English camera language, Zt,s,r,f jump
 * (tab, sub-tab, row, focus 0 tabs 1 sub-tabs 2 list), Y<key> add a My Menu key, N end the firmware screen of a hand-over,
 * r1/r0 recording, G<item>,<page>,<state> force a native row state, W write NOVA.CFG (printed).
 * Build: cc -O2 -w -DCUBE_HOST -o host/sim host/sim.c host/nm_mock.c src/s9menu.c src/gfx.c src/menu.c src/pages.c src/feat.c
 *        src/looks.c src/assets.c src/lut3d.c src/cube.c src/opengate.c src/ui.c src/can.c src/filmdb.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../src/menu.h"
#include "../src/feat.h"
#include "../src/gfx.h"
#include "../src/can.h"
#include "../src/s9menu.h"                          /* S9: */
#include "../src/natmenu.h"
#include "../src/ui.h"
#include "../src/boot.h"
#include "../src/i18n.h"
void pages_lang_names(void);
extern int nm_mock_lang, nm_mock_recording; int nm_mock_native_item(void); void nm_mock_native_exit(void); void nm_mock_set_state(int i, int which, int st);
void pages_init(void);
static unsigned char fwmem[0x1000]; static u32 bb[SCR_W * SCR_H], now_ms;
static u8 *prog; static long proglen;
void *p_memcpy(void *d, const void *s, u32 n) { return memcpy(d, s, n); }
void *p_memset(void *d, int c, u32 n) { return memset(d, c, n); }
u32 p_ticks(void) { return now_ms + 754000; }
int p_file_read(const char *p, void *d, u32 m) { (void)p; (void)d; (void)m; return -1; }
static FILE *strm;
int p_fopen(const char *p) { if (strstr(p, "NOVALUTS")) { strm = fopen("out/NOVALUTS.BIN", "rb"); return strm ? 0 : -1; } if (strstr(p, "NOVALANG")) { strm = fopen(getenv("NOVALANG") ? getenv("NOVALANG") : "out/NOVALANG.BIN", "rb"); return strm ? 0 : -1; } return -1; }
int p_fread(void *d, u32 n) { return strm ? (int)fread(d, 1, n, strm) : -1; }
void p_fclose(void) { if (strm) fclose(strm); strm = 0; }
int p_fseek(u32 off) { return strm && !fseek(strm, (long)off, SEEK_SET) ? 0 : -1; }
int p_fsize(void) { if (!strm) return -1; long c = ftell(strm); fseek(strm, 0, SEEK_END); long n = ftell(strm); fseek(strm, c, SEEK_SET); return (int)n; }
void *p_lease(u32 n) { return malloc(n); } void p_unlease(void *p) { free(p); }
int p_file_write(const char *p, const void *s, u32 l) { (void)s; printf("write %s %u bytes\n", p, l); return (int)l; }
static u8 *mem(u32 a) { static u8 ov[0x200000]; static u32 ova[4096]; static int n; (void)ova; (void)n;
    if (prog && a >= 0x20000 && a < 0x20000 + (u32)proglen) return prog + (a - 0x20000);
    if (a >= 0x40000 && a < 0x41000) return fwmem + (a - 0x40000);
    return ov + (a & 0x1fffff); }
u8 p_peek8(u32 a) { return *mem(a); } u16 p_peek16(u32 a) { return (u16)(p_peek8(a) | p_peek8(a + 1) << 8); } u32 p_peek32(u32 a) { return p_peek16(a) | (u32)p_peek16(a + 2) << 16; }
void p_poke8(u32 a, u8 v) { *mem(a) = v; } void p_poke16(u32 a, u16 v) { p_poke8(a, (u8)v); p_poke8(a + 1, (u8)(v >> 8)); } void p_poke32(u32 a, u32 v) { p_poke16(a, (u16)v); p_poke16(a + 2, (u16)(v >> 16)); }
void p_code_patch(u32 a, const u8 *b, u32 n) { for (u32 i = 0; i < n; i++) p_poke8(a + i, b[i]); printf("patch %#x\n", a); }
u32 p_call(u32 f, u32 a, u32 b, u32 c, u32 d) { (void)a; (void)b; (void)c; (void)d; printf("call %#x\n", f); return 0; }
void p_log(const char *s) { fputs(s, stdout); }
int p_screenshot(void) { return 1; }
u32 nova_raw_keys(void) { return 0x1008; }
void p_key_inject(u32 m) { (void)m; }
void p_block_flip(int on) { (void)on; }
int p_ip_hook(int on) { return on; }
int p_file_remove(const char *p) { printf("remove %s\n", p); return 0; }
int nova_running(void) { return 1; }
void ovl_tick(u32 now) { (void)now; }
int p_ui_call(u32 f, u32 a, u32 b, u32 c, u32 d) { return (int)p_call(f, a, b, c, d) + 1; }
int p_cinelike(int on) { return on; }
int p_touch_enable(int on) { return on; }
int p_theme(int on) { return on; }
int fs_get_volume(int d, void **v) { (void)d; (void)v; return -1; }
int fs_find(void *v, void *s, int *h, void *a, int *f, unsigned l, int *h2) { return -1; }
int fs_find_close(int h, int h2) { return 0; }
void *p_scratch(u32 *len) { static u32 b[0x10000]; *len = sizeof b; return b; }
/* pstyle.c contains ARM code: the simulator only needs the calls to exist */
static const unsigned char rom_fam0[0x13e];
int pstyle_refresh(void) { return 0; } void pstyle_restore_all_rows(void) {} void pstyle_restore_all_families(void) {}
int pstyle_rows_of_style(int s, int *r, int m) { (void)s; (void)r; (void)m; return 0; } void pstyle_row_ptrs(int r, u32 o[4]) { (void)r; o[0] = o[1] = o[2] = o[3] = 0; }
/* build 2 modules with firmware-only bodies */
int grain_set(int st, int sz) { (void)st; (void)sz; return 0; } void grain_off(void) {} u32 grain_state(void) { return 0; }
int g9g_hook_set(int lv) { (void)lv; return 0; } void g9g_hook_off(void) {}   /* G9G */
int mg_lmonod_install(void) { return 0; } void mg_lmonod_remove(void) {} void mg_grain_edit(u8 *img, u32 t, int s) { (void)img; (void)t; (void)s; }
static int c24s; int c24_set(int m) { c24s = m; return 0; } int c24_state_get(void) { return c24s; } void c24_poll(void) {} int c24_reason_get(void) { return 0; }
int c24_fix_poll(void) { return 0; } char c24_fixed[40], c24_fix_path[40]; int c24_full; int c24_fw_raw(int on, int e) { (void)on; (void)e; return 0; }
int sscan_set(u32 hz) { (void)hz; return 0; } void sscan_off(void) {} void sscan_poll(void) {} void ecm_set(int a, int b) { (void)a; (void)b; } void ecm_poll(void) {}
void livend_set(int m, int a) { (void)m; (void)a; } void livend_poll(u32 now, int open) { (void)now; (void)open; } int livend_hud_text(char *b) { (void)b; return 0; }
static int ucs; int ucam_init(void) { return 0; } int ucam_start_mjpeg(int a, u32 b) { (void)a; (void)b; ucs = 1; return 0; } int ucam_stop(void) { ucs = 0; return 0; }
int ucam_state(void) { return ucs; } u32 ucam_frames(void) { return ucs ? 1234 : 0; } int ucam_last_err(void) { return 0; } void ucam_poll(void) {} int ucam_hud_on, ucam_ui_on;
int pstyle_row_is_rom(int r) { (void)r; return 1; } int pstyle_install_curve(int r, const u8 *rec, int w) { (void)r; (void)rec; (void)w; return 0; }
const u8 *pstyle_rom_family(int f) { (void)f; return rom_fam0; } int pstyle_names_enable(int on) { return on; } int pstyle_current(void) { return 0; }
int p_plain_shooting(void) { return 1; }
int p_recording(void) { return 1; }
int p_battery_bars(void) { return 2; }
void p_state_text(int w, char *d) { static const char *v[] = {"M", "1/125", "F2.8", "+0.3", "00:01:24", "09:41"}; strcpy(d, v[w]); }
u32 p_rtc_ymd(void) { return 20261215u; }
int p_arena_free(void) { return 1; }
u32 p_ip_calls(void) { return 1234; }
static int overlay;
static void draw_overlay(const char *name)
{
    g_band(bb, 0, SCR_H); g_noclip(); int n = ui_hit_count(), first = 0;
    for (int i = n - 1; i >= 0; i--) if (ui_hit_get(i)->kind & HK_MODAL) { first = i; break; }
    for (int i = first; i < n; i++) { const uihit *t = ui_hit_get(i); int big = t->w >= 106 && t->h >= 84, ok = t->w >= 60 && t->h >= 60;
        if (t->w >= SCR_W - 20 && t->h >= SCR_H - 20) continue;                      /* the scrim of a sheet: not a target to size */
        if (t->kind & HK_CLIPPED) { g_rframe(t->x, t->y, t->w, t->h, 0, 1, RGB(120,120,120)); continue; }   /* a row half scrolled out */
        u32 c = big ? RGB(60,220,90) : ok ? RGB(255,190,0) : RGB(255,50,50);
        g_fill(t->x, t->y, t->w, t->h, ALPHA(c, 28)); g_rframe(t->x, t->y, t->w, t->h, 0, 1, c);
        char b[32]; snprintf(b, sizeof b, "%dx%d", t->w, t->h); g_textb(&F_XS, t->x + 3, t->y + 13, b, c, 0);
        if (!big) printf("hit-small %s id=%#x %d,%d %dx%d\n", name, t->id, t->x, t->y, t->w, t->h); }
}
static void save(const char *dir, const char *name, int over_lv)
{
    if (overlay) draw_overlay(name);
    char path[512]; snprintf(path, sizeof path, "%s/%s.ppm", dir, name); FILE *f = fopen(path, "wb"); fprintf(f, "P6 %d %d 255\n", SCR_W, SCR_H);
    for (int y = 0; y < SCR_H; y++) for (int x = 0; x < SCR_W; x++) {
        u32 c = bb[y * SCR_W + x], a = c >> 24; int r, g, b;
        /* fake live view: soft gradient scene so transparency is visible */
        int lr = 60 + x * 90 / SCR_W + y * 30 / SCR_H, lg = 90 + y * 70 / SCR_H, lb = 130 - x * 50 / SCR_W + y * 40 / SCR_H;
        if (x < 40 || x >= 680) lr = lg = lb = 0;
        if (!over_lv) lr = lg = lb = 0;
        r = (((c >> 16) & 255) * a + lr * (255 - a)) / 255; g = (((c >> 8) & 255) * a + lg * (255 - a)) / 255; b = ((c & 255) * a + lb * (255 - a)) / 255;
        fputc(r, f); fputc(g, f); fputc(b, f);
    }
    fclose(f);
}
/* same banding as the camera: 10 bands of 48 rows composed into the full image */
static u32 band[SCR_W * 48];
/* menu closed: the HUD elements as the camera composites them (ovl.c), at their default places, 4:3 picture */
static u32 spr[256 * 100];
static void blit(int x, int y, int w, int h) { for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) { u32 c = spr[j * w + i]; if (c >> 24) bb[(y + j) * SCR_W + x + i] = c; } }
static void hline(int x0, int x1, int y, int t, u32 c) { for (int j = 0; j < t; j++) for (int x = x0; x < x1; x++) bb[(y + j) * SCR_W + x] = c; }
/* b19: feat.c asks the HUD whether it composes (the simulator's preview always does) */
#include "../src/hud.h"
static hud_stats sim_hs; int hud_installed(void) { return 1; }
const hud_stats *hud_get_stats(void) { sim_hs.presents++; return &sim_hs; }
static void hud_preview(void)
{
    char t[FEAT_CHIP_TEXT]; int k = feat_chip_text(t);
    int bx = ((k & 0xff) == 5 || (k & 0xff) == 6) ? 272 : 208, by = bx == 272 ? 48 : 120;   /* b19: start-up chip at top centre */
    if (k) { g_target(spr, 0, 0, 176, 28, 176); feat_draw_chip(176, 28, t, k); blit(bx, by, 176, 28); }   /* the camera's chip slot: 176 x 28 */
    int a, b, kind = feat_guide_lines(40, 0, 680, 480, &a, &b); u32 c = feat_guide_colour();
    if (kind == 1) { hline(40, 680, a, 2, c); hline(40, 680, b, 2, c); }
    if (kind == 2) for (int y = 0; y < SCR_H; y++) { bb[y * SCR_W + a] = bb[y * SCR_W + a + 1] = c; bb[y * SCR_W + b] = bb[y * SCR_W + b + 1] = c; }
    { static const int A[6] = {0, 51, 102, 153, 204, 255}; int al = cfg.guide_dim > 0 && cfg.guide_dim <= 5 ? A[cfg.guide_dim] : 0;   /* darkening outside the frame (tiles; the camera leaves gaps at native info) */
      if (al && kind) for (int y = 0; y < SCR_H; y++) for (int x = 40; x < 680; x++) { int out = kind == 1 ? (y < a || y >= b + 2) : (x < a || x >= b + 2); if (out && !(bb[y * SCR_W + x] >> 24)) bb[y * SCR_W + x] = (u32)al << 24; } }
    if (cfg.safe == 1 || cfg.safe == 2) { int pc = cfg.safe == 1 ? 5 : 10, l = 40 + 640 * pc / 100, r = 680 - 640 * pc / 100, t = 480 * pc / 100, bo = 480 - 480 * pc / 100; u32 c2 = feat_guide_colour();
      hline(l, r, t, 3, c2); hline(l, r, bo - 3, 3, c2); for (int y = t; y < bo; y++) for (int x = 0; x < 4; x++) { bb[y * SCR_W + l + x] = c2; bb[y * SCR_W + r - 4 + x] = c2; } }
    if (cfg.rec_frame2 && p_recording()) { hline(0, SCR_W, 0, 4, RGB(235,40,40)); hline(0, SCR_W, SCR_H - 4, 4, RGB(235,40,40)); for (int y = 4; y < SCR_H - 4; y++) for (int x = 0; x < 4; x++) bb[y * SCR_W + x] = bb[y * SCR_W + SCR_W - 1 - x] = RGB(235,40,40); }
}
/* S9: stand-in for a firmware screen during a hand-over (the camera would show its own screen here) */
static void native_stub(void)
{
    int it = nm_mock_native_item(); char t[64], b[96];
    g_band(bb, 0, SCR_H); g_noclip(); g_clear(RGB(26,30,38)); nm_title(it, t, sizeof t);
    g_rframe(40, 40, 640, 400, 10, 2, RGB(120,130,150));
    snprintf(b, sizeof b, "Firmware screen: %s", t); g_textb_c(&F_LG, 360, 200, b, RGB(230,230,230), 0);
    snprintf(b, sizeof b, "fn %#x  (nm_open_native, item %d)", nm_items[it].native_fn, it); g_textb_c(&F_MD, 360, 250, b, RGB(160,170,190), 0);
    g_textb_c(&F_MD, 360, 300, "the camera owns keys and display; its exit returns to NOVA", RGB(160,170,190), 0);
}
static void frame(void)
{
    if (s9_native_poll(now_ms + 754000)) menu_open();                                  /* S9: */
    feat_tick(now_ms + 754000, menu_is_open());
    if (nm_mock_native_item() >= 0) { native_stub(); return; }                        /* S9: */
    for (int y0 = 0; y0 < SCR_H; y0 += 48) { g_band(band, y0, 48); menu_draw(); memcpy(bb + y0 * SCR_W, band, sizeof band); }
    if (!menu_is_open()) hud_preview();
}
int main(int argc, char **argv)
{
    FILE *pf = fopen("../decrypted_v12/program.plaintext.bin", "rb"); if (!pf) pf = fopen("../../decrypted_v12/program.plaintext.bin", "rb");
    if (pf) { fseek(pf, 0, SEEK_END); proglen = ftell(pf); rewind(pf); prog = malloc(proglen); if (fread(prog, 1, proglen, pf) != (size_t)proglen) return 1; fclose(pf); }
    fwmem[0x428] = 0x02; fwmem[0x429] = 0x01;
    g_init(bb); feat_init(); pages_init(); can_lease(1); menu_open();
    const char *dir = argc > 1 ? argv[1] : "."; char *sc = argc > 2 ? argv[2] : "!main";
    for (char *t = strtok(sc, " "); t; t = strtok(0, " ")) {
        u32 k = 0; int frames = 6;
        if (t[0] == '@') { save(dir, t + 1, 1); continue; }
        if (t[0] == '#') { overlay = atoi(t + 1); continue; }
        if (t[0] == 'M') { menu_set_touch_mode(atoi(t + 1)); continue; }
        if (t[0] == 'Z' && t[1] >= 'a' && t[1] <= 'z') { if (t[1] == 'i') boot_led(NB_INIT); else if (t[1] == 'p') boot_progress(atoi(t + 2)); else if (t[1] == 'r') boot_led(NB_RUNNING); else if (t[1] == 's') cfg.splash = atoi(t + 2); else if (t[1] == 'l') { cfg.lang = atoi(t + 2); i18n_tick(); pages_lang_names(); } continue; }   /* Zl<n>: NOVA language (i18n.c LANGS[])   /* phase 3: start-up indicator */
        if (t[0] == 'h' && t[1] >= '0' && t[1] <= '9') { int x, y, ms = 600; sscanf(t + 1, "%d,%d,%d", &x, &y, &ms); menu_touch(x, y, 1); for (int i = 0; i < ms / 33; i++) { now_ms += 33; menu_tick(now_ms); frame(); } menu_touch(x, y, 2); for (int i = 0; i < 3; i++) { now_ms += 33; menu_tick(now_ms); frame(); } continue; }
        if ((t[0] == 'p' || t[0] == 'u' || t[0] == 'v') && t[1] >= '0' && t[1] <= '9') { int x, y; sscanf(t + 1, "%d,%d", &x, &y); menu_touch(x, y, t[0] == 'p' ? 1 : t[0] == 'u' ? 2 : 3); for (int i = 0; i < 2; i++) { now_ms += 16; menu_tick(now_ms); frame(); } continue; }
        /* S9: */
        if (t[0] == 'E') { s9_enabled = atoi(t + 1); continue; }
        if (t[0] == 'V') { s9_guide = atoi(t + 1); continue; }
        if (t[0] == 'i' && !t[1]) { nm_mock_lang = 5; continue; }
        if (t[0] == 'e' && !t[1]) { nm_mock_lang = 1; continue; }
        if (t[0] == 'Z') { int a = 0, b2 = 0, c = 0, f = 2; sscanf(t + 1, "%d,%d,%d,%d", &a, &b2, &c, &f); if (!menu_is_open()) menu_open(); s9_goto(a, b2, c, f); continue; }
        if (t[0] == 'Y') { s9_mymenu_add_key((u16)atoi(t + 1)); continue; }
        if (t[0] == 'N') { nm_mock_native_exit(); for (int i = 0; i < 3; i++) { now_ms += 33; menu_tick(now_ms); frame(); } continue; }
        if (t[0] == 'r' && t[1]) { nm_mock_recording = atoi(t + 1); continue; }
        if (t[0] == 'G') { int a, b2, c; if (sscanf(t + 1, "%d,%d,%d", &a, &b2, &c) == 3) nm_mock_set_state(a, b2, c); continue; }
        if (t[0] == 'W') { feat_save(); continue; }
        if (t[0] == 'Q') { for (int i = 0; i < 120 && (i < 2 || menu_animating()); i++) { now_ms += 33; menu_tick(now_ms); frame(); } continue; }
        if (t[0] == '%') { int n = atoi(t + 1); clock_t c0 = clock(); for (int i = 0; i < n; i++) { menu_tick(now_ms); frame(); } double ms = (double)(clock() - c0) * 1000.0 / CLOCKS_PER_SEC / n; printf("bench %s: %.3f ms/frame\n", t + 1, ms); continue; }
        if (t[0] == 'd') { int x0, y0, x1, y1, ms = 250; if (sscanf(t + 1, "%d,%d,%d,%d,%d", &x0, &y0, &x1, &y1, &ms) < 4) continue; int n = ms / 16 + 1;
            menu_touch(x0, y0, 1); for (int i = 1; i <= n; i++) { now_ms += 16; menu_touch(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, 3); if (i % 2 == 0) { menu_tick(now_ms); frame(); } }
            menu_touch(x1, y1, 2); for (int i = 0; i < 3; i++) { now_ms += 33; menu_tick(now_ms); frame(); } continue; }
        if (t[0] == '!') { for (int i = 0; i < 12; i++) { now_ms += 33; menu_tick(now_ms); frame(); } save(dir, t + 1, 1); continue; }
        switch (t[0]) { case 'U': k = K_UP; break; case 'D': k = K_DOWN; break; case 'L': k = K_LEFT; break; case 'R': k = K_RIGHT; break; case 'S': k = K_MENU; break;
            case 'B': k = K_FN2; break; case 'H': k = K_HALF; break; case 'X': k = K_DIAL; break; case 'P': k = K_DISP; break; case 'w': frames = atoi(t + 1); break; case 'b': { int n = atoi(t + 1); for (int i = 0; i < n; i++) { now_ms += 33; menu_tick(now_ms); frame(); } frames = 0; } break; case 'O': menu_open(); break; case 'K': k = (u32)strtoul(t + 1, 0, 16); break; case 'T': menu_open(); menu_goto_tab(atoi(t + 1)); break; case 't': { int x, y; sscanf(t + 1, "%d,%d", &x, &y); menu_touch(x, y, 1); menu_touch(x, y, 2); } break; }
        if (k) menu_key(k, k);
        for (int i = 0; i < frames; i++) { now_ms += 33; menu_tick(now_ms); frame(); }
    }
    return 0;
}
