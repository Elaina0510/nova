/* NOVA features. Everything here changes RAM only (firmware image in RAM, never flash or EEPROM) and can be undone. */
#include "s9menu.h"                                 /* S9: */
#include "feat.h"
#include "hud.h"                                   /* b19: start-up chip only while the HUD composes */
#include "gfx.h"
#include "menu.h"
#include "lut3d.h"
#include "lutc.h"
#include "grain.h"
#include "monograin.h"
#include "g9grain.h"                                                  /* G9G */
#include "lutgroups.h"
#include "g9menu.h"
#include "snap.h"   /* G9P */
#include "boot.h"
#include "i18n.h"
config cfg;
const int nova_look_size = sizeof(look);       /* for the PC tools / emu.py */
static char status[80];
const char *feat_status(void) { return status; }
static void set_status(const char *s) { int i = 0; while (s[i] && i < 78) { status[i] = s[i]; i++; } status[i] = 0; }

/* ---------- tone curves ---------- */
static const u8 LAYOUT[28] = {6,6,7,7,7,7,7,7,7,7,7,7,7,7,8,8,8,8,8,8,9,9,9,9,10,11,12,12};
typedef struct { int x[29], y[29]; } knots;
static void rec_decode(const u8 *r, knots *k)
{
    k->x[0] = 0; k->y[0] = 0;
    for (int i = 0; i < 28; i++) { int n = (r[i / 2] >> (4 * (i & 1))) & 15; k->x[i + 1] = k->x[i] + (1 << n); k->y[i + 1] = k->y[i] + 32 * r[14 + i]; }
}
static int knots_at(const knots *k, int x)
{
    if (x <= 0) return 0;
    for (int i = 0; i < 28; i++) if (x <= k->x[i + 1]) return k->y[i] + (k->y[i + 1] - k->y[i]) * (x - k->x[i]) / (k->x[i + 1] - k->x[i]);
    return k->y[28];
}
static int g_tune; static int tune(int y);
static void rec_blend(const u8 *a, const u8 *b, int pct, u8 *out)      /* out = a*(100-pct) + b*pct, in the standard layout */
{
    if (!g_tune && (pct >= 100 || pct <= 0)) { const u8 *src = pct >= 100 ? b : a; for (int i = 0; i < 42; i++) out[i] = src[i]; return; }   /* pass the record through byte-exact:
                                                     re-encoding evaluated the last segment at x = 16384 although the layout ends at 16512 (one step lost at white) */
    knots ka, kb; rec_decode(a, &ka); rec_decode(b, &kb);
    for (int i = 0; i < 14; i++) out[i] = (u8)(LAYOUT[2 * i] | (LAYOUT[2 * i + 1] << 4));
    int x = 0, acc = 0;
    for (int i = 0; i < 28; i++) {
        x += 1 << LAYOUT[i]; int xe = x > 16384 ? 16384 : x;
        int y = (knots_at(&ka, xe) * (100 - pct) + knots_at(&kb, xe) * pct) / 100;
        if (g_tune) y = tune(y);
        int t = (y + 16) / 32, d = t - acc; if (d < 0) d = 0; if (d > 255) d = 255;
        out[14 + i] = (u8)d; acc += d;
    }
}
/* looks from the card: a:\LOOK01.GXL .. LOOK12.GXL made with tools/mklook.py ('GXL1', name[16], record[42], s16 saturation %) */
int n_user_looks; static look user_looks[MAX_USER_LOOKS]; static char user_names[MAX_USER_LOOKS][17]; static short user_sat[MAX_USER_LOOKS];
const look *look_get(int i) { return i <= n_looks ? &looks[i - 1] : &user_looks[i - 1 - n_looks]; }
int look_count(void) { return n_looks + n_user_looks; }
int cube_root_masks(u32 *gx3_mask, u32 *gxl_mask);
static u32 root_gx3_mask = 0xffffffffu, root_gxl_mask = 0xffffffffu;
static int root_mask_ready;
static void root_masks_refresh(void)
{
    u32 m3 = 0xffffffffu, ml = 0xffffffffu;
    if (cube_root_masks(&m3, &ml) == 0) { root_gx3_mask = m3; root_gxl_mask = ml; }
    else { root_gx3_mask = 0xffffffffu; root_gxl_mask = 0xffffffffu; }
    root_mask_ready = 1;
}
static void user_looks_scan(void)
{
    static char path[] = "a:\\LOOK00.GXL"; u8 b[64]; n_user_looks = 0;
    if (!root_mask_ready) root_masks_refresh();
    for (int i = 1; i <= MAX_USER_LOOKS; i++) {
        if (!(root_gxl_mask & (1u << i))) continue;
        path[7] = (char)('0' + i / 10); path[8] = (char)('0' + i % 10);
        if (p_file_read(path, b, 64) != 64 || b[0] != 'G' || b[1] != 'X' || b[2] != 'L' || b[3] != '1') continue;
        look *L = &user_looks[n_user_looks]; char *nm = user_names[n_user_looks];
        for (int k = 0; k < 16; k++) nm[k] = (char)b[4 + k]; nm[16] = 0; if (!nm[0]) { nm[0] = 'L'; nm[1] = 'o'; nm[2] = 'o'; nm[3] = 'k'; nm[4] = 0; }
        L->name = nm; L->desc = "Look file from the card"; for (int k = 0; k < 42; k++) L->rec[k] = b[20 + k];
        L->has_fam = 0; L->family_src = -1; L->group = 255; L->mono = 0; { int s = (short)(b[62] | b[63] << 8); user_sat[n_user_looks] = (short)(s < 0 ? 0 : s > 400 ? 400 : s); } n_user_looks++;
    }
}
int mixer_active(void) { const int *p = &cfg.cm_s0; for (int i = 0; i < 16; i++) if (p[i]) return 1; return 0; }
int hsl_luma_active(void) { for (int i = 0; i < 8; i++) if (cm_l[i]) return 1; return 0; }
int tone_active(void) { return cfg.t_contrast || cfg.t_shadows || cfg.t_highlights || cfg.t_black || cfg.t_white || cfg.t_mid; }
/* output-referred grade in Q14 (16384 = white); every term keeps black and white anchored except the two level controls */
static int tune(int y)
{
    /* Q14 throughout; every product below stays inside 32 bits (no 64-bit division: there is no runtime library) */
    if (y < 0) y = 0; if (y > 16384) y = 16384;
    int n = 16384 - y;
    if (cfg.t_mid) y += ((y * n) >> 14) * cfg.t_mid * 6 / 250;                                   /* brightness: bends the middle */
    if (y < 0) y = 0; if (y > 16384) y = 16384; n = 16384 - y;
    if (cfg.t_contrast) { int s = ((((y - 7373) * y) >> 14) * n) >> 14; y += s * cfg.t_contrast * 2 / 50; }   /* pivot 0.45 */
    if (y < 0) y = 0; if (y > 16384) y = 16384; n = 16384 - y;
    if (cfg.t_shadows) { int s = ((((((y * n) >> 14) * n) >> 14) * n) >> 14); y += s * cfg.t_shadows * 3 / 50; }
    if (y < 0) y = 0; if (y > 16384) y = 16384; n = 16384 - y;
    if (cfg.t_highlights) { int s = ((((((y * y) >> 14) * y) >> 14) * n) >> 14); y += s * cfg.t_highlights * 3 / 50; }
    if (y < 0) y = 0; if (y > 16384) y = 16384;
    int lo = cfg.t_black * 164, hi = 16384 - cfg.t_white * 164;                                 /* each step = 1 % */
    return lo + (((hi - lo) * y) >> 14);
}
static int lutfilm_active(void); int feat_film_curve_y(const u8 *tab, int s, int x); static u8 film_tab[2187] FAR;
int look_curve_y(int look, int x)
{
    knots k; u8 tmp[42];
    if (look < 0) { rec_decode(rec_standard, &k); return knots_at(&k, x); }           /* -1: untouched camera curve */
    if (look > 0 && look == cfg.look && lutfilm_active()) return feat_film_curve_y(film_tab, cfg.look_strength, x);   /* LUT film: from its table */
    g_tune = tone_active();
    if (look == 0) rec_blend(rec_standard, rec_standard, 0, tmp); else rec_blend(rec_standard, look_get(look)->rec, cfg.look_strength, tmp);
    g_tune = 0; rec_decode(tmp, &k);
    return knots_at(&k, x);
}
/* Looks through pstyle.c (map/photo-style-apply.md): every tone row of every listed style gets the look (so the look
 * does not depend on the selected Photo Style), colour goes into every style's family record, the firmware is asked to
 * recompute at the next live frame, and switching off restores the factory tables compiled into pstyle.c. */
#include "pstyle.h"
static int look_on;
static void companion_lut(void);
#include "vlogluts.h"
static int lut_vbase(void);               /* 1 = the active Live LUT has the V-Log L base (Real Time LUT model) */
#define LOOK_STYLES 7                                    /* Standard .. Portrait (Custom resolves to one of them) */
static void family_edit_all(int nfam, void (*fn)(u32 base, void *ctx), void *ctx) { for (int f = 0; f < nfam; f++) fn(FW_FAMILY_TABLE + (u32)f * FW_FAMILY_SIZE, ctx); }
static void fam_from_look(u32 base, void *ctx)
{
    const look *L = (const look *)ctx; int idx = cfg.look;
    if (L->family_src >= 0 && L->family_src < PS_FAMILIES) { const u8 *src = pstyle_rom_family(L->family_src); for (int i = 0; i < FW_FAMILY_SIZE; i++) p_poke8(base + i, src[i]); }
    else if (idx > n_looks) { const u8 *src = pstyle_rom_family(0); int s = user_sat[idx - 1 - n_looks];
        for (int i = 0; i < FW_FAMILY_SIZE; i++) p_poke8(base + i, src[i]);
        for (int i = 0; i < 8; i++) { u32 a2 = base + 0x10 + 2 * i; int v = (src[0x10 + 2 * i] | src[0x11 + 2 * i] << 8) * s / 100; if (v > 255) v = 255; p_poke16(a2, (u16)v); } }
    else if (L->has_fam) { const u8 *src = pstyle_rom_family(0); for (int i = 0; i < FW_FAMILY_SIZE; i++) p_poke8(base + i, src[i]);
        for (int i = 0; i < 16; i++) p_poke8(base + 0x10 + i, L->fam[i]); for (int i = 0; i < 128; i++) p_poke8(base + 0x40 + i, L->fam[16 + i]); }
}
static void fam_sat(u32 base, void *ctx)
{
    (void)ctx; for (int i = 0; i < 8; i++) { u32 a2 = base + 0x10 + 2 * i; int v = p_peek16(a2) * (100 + cfg.look_sat) / 100; if (v > 255) v = 255; p_poke16(a2, (u16)v); }
}
static void fam_mixer(u32 base, void *ctx)
{
    static const signed char BAND[16] = {5, 6, 7, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 5};   /* sector -> band */
    const int *ms = &cfg.cm_s0, *mh = &cfg.cm_h0; (void)ctx;
    for (int i = 0; i < 16; i++) { int b = BAND[i];
        for (int k = 0; k < 2; k++) {
            for (int t = 0; t < 2; t++) { u32 a2 = base + (t ? 0x60 : 0x40) + 2 * i + k; int v = p_peek8(a2) * (100 + ms[b]) / 100; if (v > 255) v = 255; if (v < 0) v = 0; p_poke8(a2, (u8)v); }
            for (int t = 0; t < 2; t++) { u32 a2 = base + (t ? 0xa0 : 0x80) + 2 * i + k; int v = (signed char)p_peek8(a2) + mh[b]; if (v > 127) v = 127; if (v < -128) v = -128; p_poke8(a2, (u8)v); }
        } }
}
static void grain_apply(void); static int film_load(int lk, int var);
void feat_apply_look(void)
{
    pstyle_restore_all_rows(); pstyle_restore_all_families();           /* always start from the factory data */
    look_on = 0;
    int have_look = cfg.look > 0 && cfg.look <= look_count(), vb = lut_vbase();
    if (vb) have_look = 0;
    const look *LK = have_look ? look_get(cfg.look) : 0;
    int lutfilm = LK && cfg.look <= n_looks && LK->lut >= 0;               /* build 2: base + LUT film */
    const u8 *lrec = vb ? vlog_rec : have_look ? LK->rec : 0;
    int lstr = vb || lutfilm ? 100 : cfg.look_strength;                     /* a V-Log-base LUT brings its own curve; a LUT film's base is exact, Strength goes to its LUT */
    if (lrec || tone_active()) {                                    /* tone: look blended over each row's own curve, then the tuner */
        g_tune = tone_active();
        for (int s = 0; s < LOOK_STYLES; s++) {
            int rows[8], n = pstyle_rows_of_style(s, rows, 8);
            for (int i = 0; i < n; i++) {
                u32 ptr[4]; u8 orig[42], out[42]; pstyle_row_ptrs(rows[i], ptr);
                if (!pstyle_row_is_rom(rows[i])) continue;               /* shared row already done for another style */
                for (int j = 0; j < 42; j++) orig[j] = p_peek8(ptr[0] + j);
                rec_blend(orig, lrec ? lrec : orig, lrec ? lstr : 0, out);
                pstyle_install_curve(rows[i], out, PS_A | PS_B | PS_C | PS_D);
            }
        }
        g_tune = 0;
    }
    if (!lrec && cfg.lmonod) mg_lmonod_install();                       /* camera's L.Monochrome rows -> Panasonic L.Monochrome D (G9 record) */
    if (have_look) { if (cfg.look_colour || lutfilm) family_edit_all(5, fam_from_look, (void *)LK); look_on = 1; }
    if (cfg.look_sat && !cfg.live) family_edit_all(5, fam_sat, 0);
    if (mixer_active()) family_edit_all(5, fam_mixer, 0);
    int film_missing = 0;
    if (lutfilm) { if (cfg.film_var < 0 || cfg.film_var > LK->nvar) cfg.film_var = 0; film_missing = !film_load(cfg.look, cfg.film_var); }
    companion_lut();
    feat_apply_engine();
    grain_apply();
    pstyle_refresh();                                                    /* the firmware recomputes the style at the next live frame */
    set_status(film_missing ? "Film LUT not found: copy the build-2 NOVALUTS.BIN to the card" : vb ? "V-Log L base for the Live LUT" : look_on ? "Film loaded" : (tone_active() ? "Tone tuner applied" : "Camera style restored"));
}
/* ---------- stills grain (firmware's Rough-Monochrome grain stage, grain.c / map/grain-stage.md) ----------
 * Effective level: the Grain setting (Film default / Off / Low / Standard / High); "Film default" = the loaded film's
 * stock default (looks.c), off without a film. Code patches in the still path: installed only after the user loaded a
 * film or touched Grain in this session, or restored at start-up by feat_boot_apply() when a saved level is effective
 * (grain_set() verifies the firmware bytes first and leaves it off with a status message otherwise); removed when the
 * level becomes Off. */
static int grain_session;
int still_border, still_date, still_date_style, still_glow, still_glow_str = 1;
static int look_pending;                                            /* b28 */
void feat_look_defer(void) { look_pending = 1; }
int feat_look_defer_pending(void) { return look_pending; }
int feat_grain_level(void)
{
    if (cfg.grain > 0) return cfg.grain - 1;
    return cfg.look > 0 && cfg.look <= n_looks ? looks[cfg.look - 1].grain : 0;
}
static void grain_apply(void)
{
    int lv = feat_grain_level();
    int fx = (still_border > 0 && still_border <= 6) || (still_date > 0 && still_date <= 3) || (still_glow > 0 && still_glow <= 3);
    if (!grain_session && lv && !fx) return;
    if (!grain_session && !fx) lv = 0;
    if (lv <= 0 && !fx) { g9g_hook_off(); if (grain_state() & 0x100) grain_off(); return; }
    int lumix = cfg.grain_type == 0;                                    /* G9G: Lumix grain rides on the forced Rough path */
    int sz = GRAIN_SIZE_NATIVE;
    int req_lv = lv > 0 ? lv : GRAIN_LOW;
    if (grain_set(req_lv, sz) < 0) {
        if (lv > 0) cfg.grain = 1;
        still_border = 0; still_date = 0; still_glow = 0;
        g9g_hook_off(); grain_off();
        set_status("Grain / Still FX: firmware bytes differ, left off");
        return;
    }
    if (lv > 0 && !lumix && !fx) {
        g9g_hook_off();
    } else {
        u32 flags = 0;
        if (lv > 0) flags |= lumix ? (u32)(lv & 3) : 4u;               /* bit0..1: Lumix level; bit2: Rough + stillfx */
        if (fx) {
            flags |= ((u32)(still_border & 0xf) << 4) | ((u32)(still_date & 3) << 8)
                   | ((u32)(still_date_style & 3) << 10) | ((u32)(cfg.guides & 0xf) << 12)
                   | ((u32)(still_glow & 3) << 16) | ((u32)(still_glow_str & 3) << 18);
        }
        if (g9g_hook_cfg(flags) < 0) set_status("Still hook: firmware bytes differ");
    }
}
void feat_grain_changed(void) { grain_session = 1; grain_apply(); }
void feat_stillfx_changed(void) { nova_rtc_ymd = p_rtc_ymd(); grain_apply(); }
/* ---------- video ---------- */
/* 29:59: the predicate 0xbe23e is `push {r4,lr}; bl 0xbe22e; ...`. The patch replaces the bl at 0xbe240 with
 * `movs r0,#0; pop {r4,pc}` — four bytes inside one cache line (0xbe23e itself straddles two lines, so the function
 * start is not touched). */
static const u8 LIMIT_ORIG[4] = {0xff, 0xf7, 0xf5, 0xff}, LIMIT_OFF[4] = {0x00, 0x20, 0x10, 0xbd};
void feat_apply_rec_limit(void)
{
    u32 cur = p_peek32(0xbe240);
    if (cfg.rec_limit_off) { if (cur == 0xfff5f7ffu && p_peek16(0xbe23e) == 0xb510) p_code_patch(0xbe240, LIMIT_OFF, 4); else if (cur != 0xbd102000u) { cfg.rec_limit_off = 0; set_status("Limit check not as expected: left alone"); return; } }
    else if (cur == 0xbd102000u) p_code_patch(0xbe240, LIMIT_ORIG, 4);
    set_status(cfg.rec_limit_off ? "29:59 limit removed (takes effect at next recording)" : "29:59 limit restored");
}
/* The limit for MP4 below 50 Mbps is a separate check in the recording engine (postboot2 0xd32988) — only its RAM caps are touched here. */
/* video quality override: the UI's quality id for MP4 lives in the settings mirror; ids outside the menu select encoder
 * entries the firmware carries but does not list. The original id is put back when the override is switched off. */
#define S_BASE 0x01f600c8u
static const u8 VQ_ID[] = { 0, 0x2a, 0x2d, 0x34, 0x2b, 0x2e, 0x35, 0x2c, 0x2f };   /* C4K and 24.00p ids are left out: no matching sensor readout.
   b28: "HD 720 60p" (0x14) removed: the camera's setter derives the Rec Format from the id (0x36c0c8: 0x14 -> format 0,
   AVCHD), so selecting it through the setter would switch the camera to AVCHD. Every remaining id maps to format 5 (MP4). */
/* b27 (E.29): hidden qualities selected the way the camera menu selects a quality.
 * Why b21..b25 failed on the camera: the only writer of the quality is the camera's setter 0x36c134 (menu id S+0x1db,
 * saved-settings copy U 0x400f3, recording selection S2+0x8f5, then the apply chain: badge, encoder set-up, display).
 * The camera checks the quality against the MP4 value list at .data 0x1d2100c ({u16 id, u8, u8 type, u32} rows, 0xffff
 * end) and puts a listed value back through that setter when the current one is not in the list -- so every reader
 * followed 4K again, and NOVA's one-reader hook (b25) made the recording abort after 2 s.
 * Now: (1) a copy of that list with the hidden ids added (and their 0x80 variants, as the list carries both) is built
 * in NOVA memory and the camera's references to the list are pointed at it (6 literal-pool words in program code,
 * journalled code patches, and 5 .data words, re-initialised by the firmware at boot) -- the technique of Cinelike D/V;
 * (2) the hidden id is selected by calling the setter 0x36c134 in the UI task, exactly like a menu choice;
 * (3) "Camera menu" selects the previous quality through the same setter and points the references back.
 * Like any camera-menu choice the hidden quality is saved at power-off (owner accepted). Without NOVA the list does not
 * contain it, so the camera puts a listed quality back itself; if not: Setup > Reset (recording settings). */
#define QL_ORIG   0x01d2100cu
#define QL_SET    0x0036c134u
static const u32 QL_REF_CODE[6] = { 0x209fa0, 0x20a3a8, 0x20a7e8, 0x232db4, 0x3a1404, 0x3bc074 };
static const u32 QL_REF_DATA[5] = { 0x1d24320, 0x1d24440, 0x1d24538, 0x1d245b0, 0x1d28440 };
#define QL_MAX 48
static u8 ql_list[8 * QL_MAX] __attribute__((aligned(4)));
static int vq_saved = -1, ql_on;
volatile int vq_dbg[8];                                                 /* list rows copied, hidden rows added, refs moved, setter tickets, refusals, restores */
static int ql_refs_ok(u32 want)
{
    for (int i = 0; i < 6; i++) if (p_peek32(QL_REF_CODE[i]) != want) return 0;
    for (int i = 0; i < 5; i++) if (p_peek32(QL_REF_DATA[i]) != want) return 0;
    return 1;
}
static void ql_point(u32 to)
{
    for (int i = 0; i < 6; i++) { u32 v = to; p_code_patch(QL_REF_CODE[i], (const u8 *)&v, 4); }
    for (int i = 0; i < 5; i++) p_poke32(QL_REF_DATA[i], to);
}
static int ql_install(void)                                             /* 0 ok, <0 refused (nothing changed) */
{
    if (ql_on) return 0;
    for (int i = 0; i < 6; i++) { u32 v = p_peek32(QL_REF_CODE[i]); if (v >= 0x7d0000u && v < 0x920000u) { u32 o = QL_ORIG; p_code_patch(QL_REF_CODE[i], (const u8 *)&o, 4); } }   /* leftovers */
    for (int i = 0; i < 5; i++) { u32 v = p_peek32(QL_REF_DATA[i]); if (v >= 0x7d0000u && v < 0x920000u) p_poke32(QL_REF_DATA[i], QL_ORIG); }
    if (!ql_refs_ok(QL_ORIG)) { vq_dbg[4]++; return -1; }
    int n = 0;                                                          /* copy the stock rows */
    for (; n < QL_MAX - 1; n++) { u32 e = QL_ORIG + 8u * (u32)n; if (p_peek16(e) == 0xffff) break; for (int b = 0; b < 8; b++) ql_list[8 * n + b] = p_peek8(e + (u32)b); }
    if (n == 0 || n >= QL_MAX - 1 || p_peek8(QL_ORIG + 3) != 1) { vq_dbg[4]++; return -2; }   /* not the list we expect */
    vq_dbg[0] = n; int added = 0;
    for (u32 k = 1; k < sizeof VQ_ID; k++) for (int v = 0; v < 2; v++) {
        u16 id = (u16)(VQ_ID[k] | (v ? 0x80 : 0)); int have = 0;
        for (int i = 0; i < n; i++) if ((ql_list[8 * i] | ql_list[8 * i + 1] << 8) == id) have = 1;
        if (have || n >= QL_MAX - 1) continue;
        u8 *d = &ql_list[8 * n]; for (int b = 0; b < 8; b++) d[b] = ql_list[b];   /* same row shape as the first stock row */
        d[0] = (u8)id; d[1] = (u8)(id >> 8); n++; added++;
    }
    u8 *t = &ql_list[8 * n]; for (int b = 0; b < 8; b++) t[b] = 0; t[0] = 0xff; t[1] = 0xff;
    vq_dbg[1] = added;
    __asm volatile("dmb ish" ::: "memory");
    ql_point((u32)ql_list); vq_dbg[2]++; ql_on = 1;
    return 0;
}
static int vq_is_hidden(u32 id) { for (u32 k = 1; k < sizeof VQ_ID; k++) if ((id & 0x7f) == VQ_ID[k]) return 1; return 0; }
static u32 vq_stock_fallback(void) { u32 v = p_peek16(QL_ORIG); return v == 0xffff ? 0x28 : v; }   /* first row of the camera's own list */
/* b30: hidden id = direct writes of the 8 copies + a UI redraw (b29 trace: the setter's apply chain rewrote S+0x1db,
 * S2+0x8f5 and S+0x777 to 0x28 inside the job); the setter is used only to go back to a listed quality.
 * Auto re-apply: while the option is set and not recording, a drift of S+0x1db (mode change, Rec Quality page) makes
 * NOVA write the 8 copies again (vq_trace[7] counts it).
 * b29 (E.29): the quality lives in 8 places (camera RAM diff, Creative Video and P mode, 4K24p -> 4K30p through the
 * Panasonic menu): the saved copy U 0x400f3 and 7 RAM copies -- S+0x1db (menu value, badge), S2+0x8f5 (recording
 * selection), S+0x4e3 and S+0x777 (two mirrors of the saved-settings block), live mode copy 0x1f56a58+0xabd, and the S2
 * state bytes S2-0x32cd / S2-0x2fc5. b28's setter call wrote only three of them and the apply chain re-derived the rest
 * from the stale copies (back to 0x28). Now the UI-task job writes all 8 first, then calls the camera's setter 0x36c134
 * so its apply chain (badge, encoder set-up, display) works from copies that all agree. "Camera menu" writes the 8
 * original bytes back and calls the setter with the original id. Addresses are offsets from S, S2 and the live mode copy
 * (the v1.3 rewrite moves them with those bases). Three Creative-Video heap bytes (menu/UI cache) are not touched. */
#define VQ_S2 0x01f5d0c8u
#define VQ_LM 0x01f56a58u
static u32 vq_addr(int i)
{
    switch (i) { case 0: return S_BASE + 0x1db; case 1: return VQ_S2 + 0x8f5; case 2: return S_BASE + 0x4e3; case 3: return S_BASE + 0x777;
                 case 4: return VQ_LM + 0xabd; case 5: return VQ_S2 - 0x32cd; case 6: return VQ_S2 - 0x2fc5; default: return 0x000400f3u; }
}
static u8 vq_orig8[8]; static int vq_orig_ok;
/* vq_trace = {id asked, jobs run, restores, 8 bytes right after the job (packed), 8 bytes 2 s later (packed)} */
volatile u32 vq_trace[8]; static u32 vq_job_t;
static u32 vq_pack(int hi) { u32 v = 0; for (int i = 0; i < 4; i++) v |= (u32)p_peek8(vq_addr(i + 4 * hi)) << (8 * i); return v; }
int vq_set_job(u32 id, u32 restore, u32 b, u32 c)
{
    (void)b; (void)c;
    if (!restore && !vq_orig_ok) { for (int i = 0; i < 8; i++) vq_orig8[i] = p_peek8(vq_addr(i));
        if (vq_is_hidden(vq_orig8[0])) for (int i = 0; i < 8; i++) vq_orig8[i] = (u8)vq_stock_fallback();   /* a hidden id saved before the restart */
        vq_orig_ok = 1; }
    if (restore) { if (!vq_orig_ok) return -1; for (int i = 0; i < 8; i++) p_poke8(vq_addr(i), vq_orig8[i]); id = vq_orig8[0]; vq_orig_ok = 0; vq_trace[2]++;
                   ((void (*)(u32))(QL_SET | 1))(id); }                  /* a listed quality: the setter's apply chain re-syncs everything */
    else { for (int i = 0; i < 8; i++) p_poke8(vq_addr(i), (u8)id);    /* b30: no setter (its apply chain put 0x28 back on the camera) */
           ((void (*)(void))(0x002bd114u | 1))(); }                    /* UI redraw request: the badge repaints */
    vq_trace[0] = id; vq_trace[1]++; vq_trace[3] = vq_pack(0); vq_trace[4] = vq_pack(1);
    vq_job_t = p_ticks(); if (!vq_job_t) vq_job_t = 1;
    return 0;
}
static int vq_want;                                                    /* hidden id while the option is set, 0 otherwise */
static void vq_trace_tick(u32 now)
{
    static u32 last, pend;
    if (vq_job_t && now - vq_job_t >= 2000u) { vq_trace[5] = vq_pack(0); vq_trace[6] = vq_pack(1); vq_job_t = 0; }
    if (!vq_want || now - last < 500u) return;
    last = now;
    if (p_recording() || p_peek8(S_BASE + 0x15c) != 5) return;                 /* never while recording; MP4 only */
    if (p_peek8(S_BASE + 0x1db) == (u8)vq_want) { pend = 0; return; }
    if (!pend) { pend = now ? now : 1; return; }                               /* drifted: re-apply after it stayed so 1 s */
    if (now - pend < 1000u) return;
    pend = 0; if (p_ui_call((u32)&vq_set_job | 1, (u32)vq_want, 0, 0, 0) >= 0) vq_trace[7]++;
}
static int qv_on; static void qv_restore_stock(void);
void feat_vq_boot_check(void)                    /* b27: a hidden id saved by the camera while NOVA's override is off -> a listed one */
{
    if (!qv_on) qv_restore_stock();                                    /* b31: validator patches left by an earlier instance */
    u32 cur = p_peek8(S_BASE + 0x1db);
    if (!cfg.vq && vq_is_hidden(cur) && p_peek8(S_BASE + 0x15c) == 5) { p_ui_call(QL_SET | 1, vq_stock_fallback(), 0, 0, 0); vq_dbg[5]++; }
}
/* b31: the camera's quality validator 0x3677b0 (asked by the getter 0x211d04 at REC start and mode entry; a "no" makes
 * 0x3678be substitute a listed quality and the copies are rewritten -> 4K) rejects the hidden ids twice:
 *   (1) MP4 + quality record type 2 (record table 0x1d79084+0x60, +0x1c; every hidden id is type 2, listed ones 1):
 *       "cmp r0,#2; beq reject" at 0x3677f0 -> the beq at 0x3677f2 (3e d0) becomes a nop (00 bf);
 *   (2) the id must be in the allowed u16 list 0x61fa04 / 0x61fa2a (picked by 0x2b9152; third list 0x61fa50 untouched):
 *       the literal words 0x367b78 / 0x367b7c are pointed at NOVA copies with the hidden ids (and 0x80 variants) added.
 * Installed only while a hidden quality is selected, removed on "Camera menu"; journalled code patches, original bytes
 * and literal values checked first (v1.3: addresses through the rewrite; a mismatch refuses, vq_dbg[6] bit flags). */
#define QV_CMP   0x003677f0u                      /* cmp r0,#2 (02 28) + beq (3e d0): one aligned word */
#define QV_LIT0  0x00367b78u
#define QV_LIT1  0x00367b7cu
#define QV_TAB0  0x0061fa04u
#define QV_TAB1  0x0061fa2au
static u16 qv_tab[2][48]; static int qv_on;
static int qv_copy(u32 src, u16 *d)
{
    int n = 0; while (n < 30) { u16 v = p_peek16(src + 2u * (u32)n); if (v == 0xffff) break; d[n++] = v; }
    if (n == 0 || n >= 30) return -1;
    for (u32 k = 1; k < sizeof VQ_ID; k++) for (int f = 0; f < 2; f++) { u16 id = (u16)(VQ_ID[k] | (f ? 0x80 : 0)); int have = 0; for (int i = 0; i < n; i++) if (d[i] == id) have = 1; if (!have && n < 46) d[n++] = id; }
    d[n] = 0xffff; return n;
}
static int qv_install(void)
{
    if (qv_on) return 0;
    if (p_peek32(QV_CMP) != 0xd03e2802u) { vq_dbg[6] |= 0x100; return -1; }
    if (p_peek32(QV_LIT0) != QV_TAB0 || p_peek32(QV_LIT1) != QV_TAB1) { vq_dbg[6] |= 0x200; return -1; }
    if (qv_copy(QV_TAB0, qv_tab[0]) < 0 || qv_copy(QV_TAB1, qv_tab[1]) < 0) { vq_dbg[6] |= 0x400; return -1; }
    __asm volatile("dmb ish" ::: "memory");
    u32 a = (u32)qv_tab[0], b = (u32)qv_tab[1], w = 0xbf002802u;
    p_code_patch(QV_LIT0, (const u8 *)&a, 4); p_code_patch(QV_LIT1, (const u8 *)&b, 4);
    p_code_patch(QV_CMP, (const u8 *)&w, 4);                           /* cmp r0,#2 ; nop */
    qv_on = 1; vq_dbg[6] |= 1; return 0;
}
static void qv_restore_stock(void)                /* also used at start: leftovers of an earlier NOVA instance */
{
    u32 a = QV_TAB0, b = QV_TAB1, w = 0xd03e2802u, v;
    if (p_peek32(QV_CMP) == 0xbf002802u) p_code_patch(QV_CMP, (const u8 *)&w, 4);
    v = p_peek32(QV_LIT0); if (v != QV_TAB0 && v >= 0x7d0000u && v < 0x920000u) p_code_patch(QV_LIT0, (const u8 *)&a, 4);
    v = p_peek32(QV_LIT1); if (v != QV_TAB1 && v >= 0x7d0000u && v < 0x920000u) p_code_patch(QV_LIT1, (const u8 *)&b, 4);
}
static void qv_remove(void) { if (!qv_on) return; qv_restore_stock(); qv_on = 0; vq_dbg[6] &= ~1; }
static void ql_remove(void)
{
    if (!ql_on) return;
    for (int i = 0; i < 6; i++) if (p_peek32(QL_REF_CODE[i]) == (u32)ql_list) { u32 o = QL_ORIG; p_code_patch(QL_REF_CODE[i], (const u8 *)&o, 4); }
    for (int i = 0; i < 5; i++) if (p_peek32(QL_REF_DATA[i]) == (u32)ql_list) p_poke32(QL_REF_DATA[i], QL_ORIG);
    ql_on = 0;
}
/* 4K bitrate [video-fix 32]: the slot copy of an encoder entry has its target w15 clamped to w17 x 48 Mbps (0x2d17d4;
 * w17 = 2 in every 4K entry, the speed percent 0x01d6d838 is 100) and every per-mode rate-control value is then scaled by
 * clamped/target (0x2d1816: 0x378-byte record, 0x2d1a82: 12-byte record). That is why 200/192 M gave 54 Mbps: the target
 * stayed 96 M and the rate-control values were halved. Fix: w17 = ceil(target / 48 M) and the bitrate-proportional values
 * of each mode's records (+0x1a0, +0x1f8 / words 0, 1; 2x in the 200 M FHD entry 37) scaled by target / 96 M.
 * Buffer w0 stays stock unless br_w0 is set (bytes; the largest table value is 0x4200000). */
#define ENC_TABLE 0x01d69b38u
static const u8 ENC_4K[] = { 9, 10, 24, 19, 21, 26, 13, 14 };   /* [video-fix 23] + 19 (4K 24.00p, mode 39), 21 / 26 (open gate key 0x94: 4:3 24.00 / 23.976) */
static const u8 MODE_4K[] = { 27, 28, 44, 39, 41, 46, 31, 32 }; /* engine mode of each entry (0x341302 is mode -> entry; checked at run time) */
static const u32 BR[] = { 0, 125000000u, 150000000u, 200000000u };
static const u16 BR_REC[] = { 0x1a0, 0x1f8 };                     /* 0x33c83a record words scaled with the bitrate */
static u32 br_orig[8][4], br_rec[8][4]; static u32 br_ra[8], br_rb[8]; static int br_saved;
volatile u32 br_w0;                                              /* 0 = stock stream buffer; else bytes (0x1000000..0x4200000) */
int br_dbg[4];
/* open gate and full-width 4K (opengate.c, map/open-gate.md): readout row of 4K Photo, engine key, "normal movie" file
 * marking, 4:3 aspect. The sensor window follows the camera's own Aspect Ratio setting, which must match. */
int og_state(void); int og_set(int mode); int og_is24(void); int og_drive_4kphoto(void); void og_refresh(int re_qid);
int og_video_ok(void);   /* v14: true only in Creative Video (the S dial shares D_MODE 0x11) */
u32 og_aspect_want(void); int og_is169(void);   /* v6: this build's open gate aspect (0x100 4:3 / 0x300 16:9), opengate.c */
int c24_set(int mode); int c24_state_get(void); void c24_poll(void); int c24_reason_get(void); int c24_fix_poll(void);   /* expo.c (map/expo-timing.md, map/video-fix.md) */
int sscan_set(u32 hz_x100); void sscan_off(void); void sscan_poll(void);
void ecm_set(int on, int autoiso_only); void ecm_poll(void);
void livend_set(int mode, int auto_on); void livend_poll(u32 now, int open); int livend_hud_text(char *b);
int live_nd, live_nd_auto;
static int og_suspended; static u8 og_resume_cnt;
static u32 og_settle_at;
/* b29: the Creative Video dial code differs per body - the GX85 (this build) reads 0x11, the GX80 value the upstream
 * code was written against is 0x0d, and 0x12 is M/stills. Every Open Gate mode test uses this one constant; while the
 * apply gate and the resume test disagreed, Open Gate suspended in stills and never came back on the dial return. */
#define OG_DM_VIDEO 0x11u
/* v9: og24_allow (the open gate kind: 6 = 4:3 24.00p, 8 = 16:9 full width) is derived from the menu value
 * cfg.open_gate (0 off / 1 4:3 / 2 16:9) instead of being a build constant. Everything that asks "which aspect does
 * this build need" (og_aspect_want, and so this file's pre_ok, the paused/resume text and og_set's -6) reads it. */
extern volatile u32 og24_allow; int og_kind_get(void);
static void og_mode_sync(void) { og24_allow = cfg.c24 == 4 ? 8u : 6u; }
static void gate_apply(void)
{
    /* [video-fix 23] 4:3 24p (kind 6, Open gate) and 16:9 wide (kind 8, moved under 4K 24p = 4) */
    static const char *const ERR[] = {"", "firmware bytes differ: not applied", "not while recording", "needs Rec Format MP4", "leave 4K Photo drive mode first",
        "", "set the camera's Aspect Ratio to 4:3 first", "set Rec Quality 4K 24p first", "", "switch 4K 24p off first", "disabled (og24_allow)", "window values invalid (og_fh_* / og_win_*)"};
    static char msg[80];
    int cur = og_state(), was169 = og_is169();
    if (cfg.open_gate && cfg.c24 == 4) {
        if (cur && was169) { cfg.open_gate = 0; set_status("Open gate: switch 4K 24p off first"); return; }
        if (cur && !was169) { cfg.c24 = 0; set_status("4K 24p: switch Open gate off first"); return; }
        cfg.c24 = 0;
    }
    if (cfg.c24 == 4 && cfg.vq) { cfg.c24 = 0; set_status("4K 24p: set Hidden quality back to Camera menu first"); return; }
    if (cfg.c24 == 4 && c24_state_get()) {
        if (c24_set(0) < 0) { cfg.c24 = c24_state_get(); set_status("4K 24p: not while recording"); return; }
    }
    og_mode_sync();                                                          /* menu value -> og24_allow (kind 6 / 8) */
    int want = (cfg.open_gate || cfg.c24 == 4) ? 1 : 0;
    if (want && og_is24() && cur == want && og_kind_get() != (int)og24_allow) { og_set(0); cur = 0; }   /* 4:3 <-> 16:9 */
    if (!want) { og_suspended = 0; og_resume_cnt = 0; }
    if (cur == want) { if (!want && !cfg.c24) set_status("Open gate off"); return; }
    int r = og_set(want);
    if (r < 0) { og_suspended = 0; og_resume_cnt = 0; msg[0] = 0; char *q = s_cat(msg, tr(cfg.c24 == 4 ? "4K 24p: " : "Open gate: "));
        if (r == -6) s_catn(q, og_aspect_want() == 0x300u ? "set the camera's Aspect Ratio to 16:9 first" : "set the camera's Aspect Ratio to 4:3 first", msg + sizeof msg);
        else s_catn(q, ERR[-r <= 11 && ERR[-r][0] ? -r : 1], msg + sizeof msg);
        if (cfg.c24 == 4) cfg.c24 = 0; else cfg.open_gate = 0;
        set_status(msg); return; }
    og_suspended = 0; og_resume_cnt = 0;
    og_refresh(want);
    extern int og_is24c(void);
    set_status(!want ? (was169 ? "4K 24p off: camera quality back to 4K 23.98p" : "Open gate off")
             : og_is169() ? "4K 24p 16:9 full width on"
             : og_is24c() ? "Open gate 4:3 24.00p on" : "Open gate 4:3 23.98p on");
}
/* 4K 24p (expo.c): 1 = 24.00p stock crop, 2 = 23.98p full width, 3 = 24.00p full width; 4 = 16:9 wide (opengate.c kind 8). */
static void c24_apply(void)
{
    static const char *const OK[] = {"4K 24p off: camera quality back to 4K 23.98p", "4K 24.00p set: re-enter movie mode", "4K 23.98p full width set: re-enter movie mode", "4K 24.00p full width set: re-enter movie mode"};
    if (cfg.c24 == 4) return;                                                /* handled by gate_apply() via opengate.c kind 8 */
    int cur = c24_state_get(); if (cur == cfg.c24) return;
    if (cfg.c24) {
        const char *why = og_state() > 0 ? "4K 24p: switch Open gate off first" : cfg.vq ? "4K 24p: set Hidden quality back to Camera menu first"
                        : p_peek8(S_BASE + 0x15c) != 5 ? "4K 24p needs Rec Format MP4" : p_recording() ? "4K 24p: not while recording" : 0;
        if (why) { cfg.c24 = cur; set_status(why); return; }
    }
    /* [video-fix] every refusal names its reason (c24_set codes in expo.c) */
    static const char *const ERR[] = {"", "4K 24p: not while recording", "4K 24p: engine key row 0x1037af4 (key 0x79) not stock: not applied",
        "4K 24p: mode-8 timing record not stock (0x6ba41e..): not applied", "4K 24p full width: readout tables not stock (0x280a00 / 0x6b5a28 / LVM 35 / 0x6ba8d0): not applied",
        "4K 24p: timing table end (0x6ba8dc) not stock: not applied", "4K 24p: camera UI task not reachable, quality not set: nothing applied",
        "4K 24p full width: set the camera's Aspect Ratio to 16:9 first", "4K 24p: set Rec Quality to 4K 24p in the camera menu first"};
    int r = c24_set(cfg.c24);
    if (r < 0) { cfg.c24 = c24_state_get(); set_status(ERR[-r <= 8 ? -r : 1]); return; }
    set_status(OK[cfg.c24 & 3]);
}
/* b20: the 4K bitrate override is OFF for users. On the camera (b18), 125 Mbps made recordings stop before they started
 * and afterwards EVERY recording stopped at once, also after "Camera" restored every table byte-exact (proven in the
 * emulator against the .data initialiser) and after a power-switch restart; only a battery pull cleared it. So the camera
 * keeps a failure state outside the tables NOVA touches (not understood yet; w17 = 3 / 4, which no stock entry uses, is the
 * prime suspect: the genuine 200 Mbps FHD entries keep w17 = 2). Until that is understood the option is hidden and forced
 * to "Camera"; br_experimental (USB / emulator only) keeps the old path testable. Stock reference = the firmware's own .data
 * initialiser in the program image (scatter-load table 0x3c518: 0x7706ec -> 0x1d20000, copied at every boot). */
volatile u32 br_experimental = 1;               /* 1.0: shipped as "4K bitrate (experimental)": row visible, Camera at every start */
#define DATA_RAM  0x01d20000u
#define DATA_INIT 0x007706ecu
static u32 stock32(u32 a) { return p_peek32(a - DATA_RAM + DATA_INIT); }
int br_restore_count, br_check_runs;
static int br_stock_restore(void)            /* every location the bitrate code can write, compared with stock; repairs */
{
    u32 (*const mode_entry)(u32) = (u32 (*)(u32))(0x341302u | 1), (*const mode_rc)(u32) = (u32 (*)(u32))(0x33c83au | 1),
        (*const mode_r12)(u32) = (u32 (*)(u32))(0x33dca8u | 1);
    int n = 0; br_check_runs++;
    for (int i = 0; i < 8; i++) {
        u32 e = ENC_TABLE + 0x68 * ENC_4K[i], a[8]; int k = 0;
        a[k++] = e; a[k++] = e + 0x14; a[k++] = e + 0x3c; a[k++] = e + 0x44;
        if (mode_entry(MODE_4K[i]) == e) { u32 ra = mode_rc(MODE_4K[i]), rb = mode_r12(MODE_4K[i]);
            if (ra) { a[k++] = ra + BR_REC[0]; a[k++] = ra + BR_REC[1]; }
            if (rb) { a[k++] = rb; a[k++] = rb + 4; } }
        for (int j = 0; j < k; j++) if (a[j] >= DATA_RAM && a[j] < DATA_RAM + 0x6c000u && p_peek32(a[j]) != stock32(a[j])) { p_poke32(a[j], stock32(a[j])); n++; }
    }
    br_restore_count += n; return n;
}
static void br_apply(void)
{
    if (!br_experimental) cfg.br4k = 0;
    if (cfg.br4k == 0) { if (!p_recording()) br_dbg[0] = -br_stock_restore(); return; }
    u32 (*const mode_entry)(u32) = (u32 (*)(u32))(0x341302u | 1), (*const mode_rc)(u32) = (u32 (*)(u32))(0x33c83au | 1),
        (*const mode_r12)(u32) = (u32 (*)(u32))(0x33dca8u | 1);
    if (!br_saved) {
        for (int i = 0; i < 8; i++) {
            u32 e = ENC_TABLE + 0x68 * ENC_4K[i];
            br_orig[i][0] = p_peek32(e + 0x14); br_orig[i][1] = p_peek32(e + 0x3c); br_orig[i][2] = p_peek32(e + 0x44); br_orig[i][3] = p_peek32(e);
            br_ra[i] = br_rb[i] = 0;
            if (mode_entry(MODE_4K[i]) == e) { br_ra[i] = mode_rc(MODE_4K[i]); br_rb[i] = mode_r12(MODE_4K[i]); }
            if (br_ra[i]) { br_rec[i][0] = p_peek32(br_ra[i] + BR_REC[0]); br_rec[i][1] = p_peek32(br_ra[i] + BR_REC[1]); }
            if (br_rb[i]) { br_rec[i][2] = p_peek32(br_rb[i]); br_rec[i][3] = p_peek32(br_rb[i] + 4); }
        }
        br_saved = 1;
    }
    if (p_recording()) return;                                     /* never change the rate set-up under a running encoder */
    int n = 0;
    for (int i = 0; i < 8; i++) {
        u32 e = ENC_TABLE + 0x68 * ENC_4K[i];
        if (br_orig[i][0] != 100000000u || br_orig[i][1] != 96000000u || br_orig[i][2] != 2) continue;   /* not the table we expect */
        u32 pk = br_orig[i][0], tg = br_orig[i][1], cls = br_orig[i][2], w0 = br_orig[i][3], num = 1, den = 1;
        if (cfg.br4k > 0 && cfg.br4k < (int)(sizeof BR / sizeof BR[0])) {
            pk = BR[cfg.br4k]; tg = pk / 100 * 96; cls = (tg + 47999999u) / 48000000u;
            num = tg / 1000000u; den = br_orig[i][1] / 1000000u;     /* 120/96, 144/96, 192/96 */
            if (br_w0 >= 0x1000000u && br_w0 <= 0x4200000u) w0 = br_w0 & ~0xffffu;
        }
        p_poke32(e + 0x14, pk); p_poke32(e + 0x3c, tg); p_poke32(e + 0x44, cls); p_poke32(e, w0);
        if (br_ra[i]) { p_poke32(br_ra[i] + BR_REC[0], br_rec[i][0] * num / den); p_poke32(br_ra[i] + BR_REC[1], br_rec[i][1] * num / den); }
        if (br_rb[i]) { p_poke32(br_rb[i], br_rec[i][2] * num / den); p_poke32(br_rb[i] + 4, br_rec[i][3] * num / den); }
        n++;
    }
    br_dbg[0] = n; br_dbg[1] = cfg.br4k; br_dbg[2] = (int)br_ra[2]; br_dbg[3] = (int)br_rb[2];
}
void feat_apply_video(void)
{
    u32 q = S_BASE + 0x1db;
    gate_apply();
    c24_apply();
    if (cfg.vq > 0 && (c24_state_get() || cfg.c24 == 4)) { cfg.vq = 0; set_status("Hidden quality: switch 4K 24p off first"); }
    if (cfg.vq > 0 && cfg.vq < (int)sizeof VQ_ID) {
        if (p_peek8(S_BASE + 0x15c) != 5) { set_status("Quality override needs Rec Format = MP4"); cfg.vq = 0; }
        else if (ql_install() < 0 || qv_install() < 0) { cfg.vq = 0; set_status("Hidden quality: camera quality checks not as expected, not applied"); }
        else { if (vq_saved < 0) { vq_saved = p_peek8(q); if (vq_is_hidden((u32)vq_saved)) vq_saved = (int)vq_stock_fallback(); }   /* persisted hidden id after a restart */
               int t = p_ui_call((u32)&vq_set_job | 1, VQ_ID[cfg.vq], 0, 0, 0); if (t >= 0) vq_dbg[3]++; vq_want = VQ_ID[cfg.vq];
               { extern int c24_fix_extra; c24_fix_extra = VQ_ID[cfg.vq]; } /* b32: repair the LPCM clips after recording (b34: the id picks the tag) */   /* the camera's own setter, in the UI task (instrumented) */
               set_status(t >= 0 ? "Hidden quality selected (camera setter)" : "Hidden quality: camera UI task not reachable"); }
    }
    if (cfg.vq == 0) { vq_want = 0; extern int c24_fix_extra; c24_fix_extra = 0; }
    if (cfg.vq == 0 && vq_saved >= 0) { if (vq_orig_ok) p_ui_call((u32)&vq_set_job | 1, 0, 1, 0, 0); else p_ui_call(QL_SET | 1, (u32)vq_saved, 0, 0, 0); vq_saved = -1; vq_dbg[5]++; set_status("Camera quality restored"); }
    if (cfg.vq == 0 && vq_saved < 0) { ql_remove(); qv_remove(); }     /* after the setter put a listed quality back */
    br_apply();
}

/* Synchro Scan (expo.c): exposure 1/(hz) s in Creative Video mode while the camera's Tv stays at the value it had when
 * switched on (the camera keeps showing that standard Tv; NOVA's chip shows the frequency) */
void feat_apply_ecm(void) { ecm_set(cfg.ecm, 0); set_status(cfg.ecm ? "Exposure compensation in M: on (dial click as in P/A/S)" : "Exposure compensation in M: off"); }
void feat_apply_livend(void)
{
    static const char *const L[] = { "Sim ND off", "Sim ND: ND4 (4 frames)", "Sim ND: ND8 (8 frames)", "Sim ND: ND16 (16 frames)", "Sim ND: ND32 (32 frames)", "Sim ND: ND64 (64 frames)" };
    livend_set(live_nd, live_nd_auto);
    set_status(L[(live_nd >= 0 && live_nd <= 5) ? live_nd : 0]);
}
void feat_apply_sscan(void)
{
    if (!cfg.sscan) { sscan_off(); set_status("Synchro Scan off"); return; }
    int r = sscan_set((u32)cfg.sscan_hz);
    if (r == -2) { cfg.sscan = 0; set_status("Synchro Scan works in Creative Video mode (M or S): switch the mode dial first"); return; }
    if (r == -3) { cfg.sscan = 0; set_status("Synchro Scan: set the Creative Video exposure mode to S or M"); return; }
    if (r < 0) { cfg.sscan = 0; set_status("Synchro Scan: frequency out of range"); return; }
    set_status("Synchro Scan on (Creative Video)");
}
int feat_sscan_text(char *b)                     /* "SS 50.00 Hz"; 0 = off */
{
    if (!cfg.sscan) { b[0] = 0; return 0; }
    char *p = s_cat_raw(b, "SS "); p += fmt_int(p, cfg.sscan_hz / 100); *p++ = '.'; *p++ = (char)('0' + cfg.sscan_hz / 10 % 10); *p++ = (char)('0' + cfg.sscan_hz % 10); *p = 0; s_cat_raw(p, " Hz");
    return 1;
}
/* USB webcam (usbcam.c, map/webcam.md): the firmware's Wi-Fi live-view JPEG pipeline without Wi-Fi, frames pulled by
 * live/gx80cam.py over USB. Exclusive with NOVA's live analysis (same capture service). */
#include "usbcam.h"
void feat_webcam_toggle(void)
{
    if (ucam_state() == UCAM_ST_RUN) { ucam_stop(); set_status("USB webcam stopping"); return; }
    if (ucam_state() == UCAM_ST_STOPPING) { set_status("USB webcam is stopping"); return; }
    int r = ucam_start_mjpeg(UCAM_SZ_1920 | UCAM_F2_VFMT | UCAM_F2_LAYERJPEG | UCAM_F2_TVCOND | UCAM_F2_ATTACH, 0);   /* b25: the
                                                   1080p HDMI stream (virtual cable), as the PC app starts it */
    static const char *const E[] = {"", "USB webcam: busy state", "USB webcam: Wi-Fi live view is running", "USB webcam: firmware callbacks differ, not started", "USB webcam: no live-view capture (recording mode needed)", "USB webcam: only in plain live view, not recording", "USB webcam: configuration refused"};
    set_status(r < 0 ? E[-r <= 6 ? -r : 1] : "USB webcam on");
}
const char *feat_webcam_text(void)
{
    static char b[48]; char *p = b; b[0] = 0; int st = ucam_state();
    if (st == UCAM_ST_RUN) { p = s_catn(p, tr("Running  "), b + sizeof b - 16); p += fmt_int(p, (int)ucam_frames()); s_catn(p, tr(" frames"), b + sizeof b); }
    else if (st == UCAM_ST_STOPPING) s_catn(p, tr("Stopping"), b + sizeof b - 16);
    else if (ucam_last_err()) { p = s_catn(p, tr("Off  (error "), b + sizeof b - 16); p += fmt_int(p, ucam_last_err()); s_catn(p, ")", b + sizeof b); }
    else s_catn(p, tr("Off"), b + sizeof b - 16);
    return b;
}
int feat_webcam_running(void) { return ucam_state() != UCAM_ST_OFF; }
/* ---------- audio: automatic level control (applies at record start) ---------- */
void feat_apply_assist(void)
{
    u8 alc = p_peek8(0x1d6fd78 + 0x1c); if (alc <= 1) p_poke8(0x1d6fd78 + 0x1c, cfg.alc_off ? 0 : 1);
    set_status(cfg.alc_off ? "Auto level control off" : "Auto level control on");
}
void feat_note(const char *m, u32 ms);
/* ---------- live image engine: edits applied to every register image right before the hardware gets it ----------
 * The hook runs in the firmware's two image-processing tasks, possibly at the same time on two cores, once per job.
 * It only reads a "plan": an immutable block published through one pointer. A new plan is built in the other block. */
typedef struct { u32 serial; u8 lut_on, lut_flags, tone_on, sat_on, texture, wb_on; int sat; short wb_r, wb_g, wb_b; u8 rec[42]; u16 packed[LUT3D_PACKED_U16] __attribute__((aligned(4))); } plan;   /* packed is copied with word loads: keep it 4-byte aligned */
static plan plans[2]; static plan *volatile cur_plan; static int plan_idx; static u32 lut_serial = 0x4e560000u;
int film_wb_on = 1, wb_shift_ab = 0, wb_shift_gm = 0;   /* per-film characteristic WB shift + manual A/B & G/M shift */
int cm_l[8];                                             /* HSL luminance shift per band (-50..50, 9x9x9 3D LUT) */
/* Per-film WB shift (ab: +amber/-blue, gm: +green/-magenta; 1 unit = +2% R/-2% B or +1% G/-1% R&B, pre-LUT linear WB).
 * Only stocks whose LUT is neutral-anchored or drifts cool on neutral whites get a shift; stocks whose LUT already
 * bakes a strong cast (Classic Neg, Vision3 250D/500T, Fuji 160C/400H/800Z, Redscale, X-Pro, Instant) stay (0,0). */
static void film_wb_of(int lk, int *ab, int *gm)
{
    static const struct { u8 id; signed char ab, gm; } T[] = {
        { 2, +3,  0},   /* Portrait 160 NC */
        { 4, +4, -1},   /* Portrait 400 */
        { 8, +4,  0},   /* Portrait 800 */
        { 9, +3, -1},   /* Fine Neg 100 (Ektar) */
        {10, +7, +1},   /* Golden 200 (Kodak Gold 200) */
        {11, +6,  0},   /* Max 400 (Kodak UltraMax 400) */
        {12, +4,  0},   /* Consumer 200 (Elite Color 200) */
        {13, +3,  0},   /* Consumer 400 (Elite Color 400) */
        {18, +1, +2},   /* Super 100 (Fuji Superia 100) */
        {19, +1, +2},   /* Super 200 (Fuji Superia 200) */
        {20, +1, +2},   /* Super 400 (Fuji Superia 400) */
        {24, +4, -1},   /* Street 200 (Agfa Vista 200) */
        {34, +3,  0},   /* Doc Chrome (Classic Chrome) */
        {35, +5,  0},   /* Chrome 25 (Kodachrome 25) */
        {36, +4, +1},   /* Chrome 64 (Kodachrome 64) */
        {37, +2,  0},   /* Chrome 200 (Kodachrome 200) */
        {38, +5,  0},   /* E-Slide (Kodak E100GX warm) */
        {67, -7, +1},   /* Tungsten 800 (CineStill 800T) */
        {68, +3,  0},   /* Daylight 50 (CineStill 50D) */
    };
    *ab = 0; *gm = 0;
    for (int i = 0; i < (int)(sizeof T / sizeof T[0]); i++) if (T[i].id == lk) { *ab = T[i].ab; *gm = T[i].gm; return; }
}
int n_luts; char lut_name[MAXLUT][20]; unsigned char lut_group[MAXLUT];
static u8 lut_tab[2187] FAR; static int lut_loaded = -1;            /* FAR: outside NOVA's image (plat.h) */
/* ---- favourites: one bit per film look (1..look_count) + a small list of LUT names, kept in NOVA.CFG ---- */
#define FILM_FAV_BYTES 32
static unsigned char film_fav[FILM_FAV_BYTES], film_fav0;
static char lut_fav[MAX_LUT_FAV][20]; static int n_lut_fav;
int fav_film(int idx) { if (idx == 0) return film_fav0; if (idx < 1 || idx > FILM_FAV_BYTES * 8) return 0; return (film_fav[(idx - 1) >> 3] >> ((idx - 1) & 7)) & 1; }
void fav_film_toggle(int idx) { if (idx == 0) { film_fav0 ^= 1; return; } if (idx < 1 || idx > FILM_FAV_BYTES * 8) return; film_fav[(idx - 1) >> 3] ^= (unsigned char)(1 << ((idx - 1) & 7)); }
static int lut_same(const char *a, const char *b) { for (int i = 0; i < 19; i++) { if (a[i] != b[i]) return 0; if (!a[i]) return 1; } return 1; }
int fav_lut(int lutidx) { if (lutidx < 0 || lutidx >= n_luts) return 0; for (int i = 0; i < n_lut_fav; i++) if (lut_same(lut_fav[i], lut_name[lutidx])) return 1; return 0; }
void fav_lut_toggle(int lutidx) { if (lutidx < 0 || lutidx >= n_luts) return;
    for (int i = 0; i < n_lut_fav; i++) if (lut_same(lut_fav[i], lut_name[lutidx])) { for (int j = i; j < n_lut_fav - 1; j++) for (int c = 0; c < 20; c++) lut_fav[j][c] = lut_fav[j + 1][c]; n_lut_fav--; return; }
    if (n_lut_fav < MAX_LUT_FAV) { for (int c = 0; c < 20; c++) lut_fav[n_lut_fav][c] = lut_name[lutidx][c]; lut_fav[n_lut_fav][19] = 0; n_lut_fav++; } }
int fav_lut_count(void) { return n_lut_fav; }
/* ---- recently loaded films (RECENT shelf), persisted in NOVA.CFG ---- */
#define MAX_RECENT 8
static int rec_film[MAX_RECENT]; static int n_rec;
int feat_recent_count(void) { return n_rec; }
int feat_recent_get(int i) { return (i >= 0 && i < n_rec) ? rec_film[i] : 0; }
void feat_recent_add(int f) { if (f <= 0) return; int k = 0; for (int i = 0; i < n_rec; i++) if (rec_film[i] != f && k < MAX_RECENT - 1) rec_film[k++] = rec_film[i]; for (int i = k; i > 0; i--) rec_film[i] = rec_film[i - 1]; rec_film[0] = f; n_rec = k + 1; }
#include "cube.h"
#define MAXCUBE 32
static char cube_names[MAXCUBE][CUBE_NAME_LEN]; static int n_cubes, first_cube;   /* standard .cube files in a:\\LUTS (8.3 names) */
static int n_pack_luts; static u8 user_lut_no[16];         /* LUTs after the pack: the built-in V-Log tables, then a:\\LUTnn.GX3 (tools/cube2gx3.py) */
static int first_gx3;                                       /* index of the first .GX3 file (= n_pack_luts + N_VLOG_LUTS) */
void feat_ip_edit(u8 *image, u32 type)
{
    const plan *p = cur_plan; (void)type;
    if (!p) return;
    if (p->wb_on) wb_scale3(image, p->wb_r, p->wb_g, p->wb_b);
    if (p->tone_on) tone_install(image, p->rec);
    if (p->sat_on) chroma_install(image, p->sat);
    if (p->lut_on) { lut3d_apply_packed(image, p->packed, p->serial); if (p->lut_flags != 5) lut3d_set_flags(image, p->lut_flags); }
    if (p->texture) mg_grain_edit(image, type, p->texture);             /* "Texture": sensor noise revealed (NR down, detail up) */
}
#define LUT_REC 2212
static const char LUT_PATH[] = "a:\\NOVALUTS.BIN";
static void luts_scan_card(void); static void lut_entry_check(int i); static void cube_cache_reset(void);
/* b29: the pack is 326 records of 2212 bytes (721 KB) and only the first 20 bytes of each are used as a name/group, so
 * reading it takes 2.9 s of the 3.3 s bring-up. The same names are therefore cached in a small side file: written once
 * after a full scan and reused on every later start. The pack's record count is encoded in the side file's NAME
 * (a:\NLTccCC.IDX, ccCC = hd[4], hd[5] in hex), so a regenerated pack (different count) is picked up automatically
 * and no header bytes are needed. If the side file is missing or short, the pack is read as before and the side file
 * is rewritten; a damaged side file never breaks the start.
 *
 * No buffer of its own: a side-file record is exactly one lut_name[] row (19 name bytes + group), so 100 rows are
 * read straight into lut_name[] and the group byte is moved to lut_group[] afterwards. The Chinese engine's arena
 * starts at _end (cn/src/cn.c) and cannot afford another 6.8 KB of BSS. */
#define LUT_IDX_NAME "a:\\NLT0000.IDX"
static int write_verified(const char *path, const char *buf, int n);
static int rd_full(u8 *p, int n)   /* fs_read returns short at a cluster boundary (the theme loader at fw.c loops for the same reason) */
{
    int off = 0;
    while (off < n) { u32 want = (u32)((n - off) > 2048 ? 2048 : (n - off)); int r = p_fread(p + off, want); if (r <= 0) break; off += r; }
    return off == n;
}
static void luts_scan(void)                       /* names and groups of every LUT in the pack */
{
    static u8 rec[LUT_REC] FAR; u8 hd[8]; n_luts = 0;
    char idx[16]; { const char *q = LUT_IDX_NAME; int k = 0; while (q[k]) { idx[k] = q[k]; k++; } idx[k] = 0; }
    if (p_fopen(LUT_PATH) == 0) {                                     /* b21: card LUTs are listed also without the pack */
    if (p_fread(hd, 8) == 8 && hd[0] == 'N' && hd[1] == 'L' && hd[2] == 'U' && hd[3] == 'T' && (hd[6] | hd[7] << 8) == LUT_REC) {
        int n = hd[4] | hd[5] << 8; if (n > MAXLUT) n = MAXLUT;
        { const char *H = "0123456789ABCDEF";                         /* the count in the file name identifies the pack */
          idx[6] = H[hd[4] >> 4]; idx[7] = H[hd[4] & 15]; idx[8] = H[hd[5] >> 4]; idx[9] = H[hd[5] & 15]; }
        if (n > 0 && p_fopen(idx) == 0) {                             /* 1. the side file first: 4 reads instead of 326 */
            int base = 0;
            while (base < n) {
                int cnt = n - base > 100 ? 100 : n - base;
                if (!rd_full((u8 *)&lut_name[base][0], cnt * 20)) break;
                for (int i = 0; i < cnt; i++) { u8 g = (u8)lut_name[base + i][19]; lut_name[base + i][19] = 0; lut_group[base + i] = g; }
                base += cnt;
            }
            p_fclose();
            n_luts = base == n ? n : 0;                               /* a short file is unusable: read the pack instead */
        }
        if (n_luts == 0 && p_fopen(LUT_PATH) == 0) {                  /* 2. no usable side file: read the pack once */
            if (p_fread(hd, 8) == 8) {
                for (int i = 0; i < n; i++) { if (p_fread(rec, LUT_REC) != LUT_REC) break; for (int k = 0; k < 19; k++) lut_name[i][k] = (char)rec[k]; lut_name[i][19] = 0; lut_group[i] = rec[20]; n_luts++; }
            }
            p_fclose();
            if (n_luts > 0) {                                         /* 3. cache what was just read, verified */
                for (int i = 0; i < n_luts; i++) lut_name[i][19] = (char)lut_group[i];
                write_verified(idx, (const char *)lut_name, n_luts * 20);
                for (int i = 0; i < n_luts; i++) lut_name[i][19] = 0;
            }
        }
    }
    p_fclose(); }
    n_pack_luts = n_luts; for (int i = 0; i < n_luts; i++) lut_entry_check(i);
    for (int i = 0; i < N_VLOG_LUTS && n_luts < MAXLUT; i++) { const char *q = vlog_lut_name[i]; int k = 0; for (; q[k] && k < 19; k++) lut_name[n_luts][k] = q[k]; lut_name[n_luts][k] = 0; lut_group[n_luts] = 0; n_luts++; }
    luts_scan_card();
}
/* b21 (D.24): only the card part (.GX3 files and \LUTS\*.cube) again: cheap (16 opens + one directory listing); run at
 * start, when the card comes back and when NOVA's menu opens. Keeps the selected card LUT only if its name is unchanged. */
/* names and groups come from files: a line break would add lines to NOVA.CFG, '|' separates names there, the group is an index */
static void lut_entry_check(int i)
{
    for (int k = 0; k < 19; k++) { u8 c = (u8)lut_name[i][k]; if (!c) break; if (c < 32 || c == 127 || c == '|') lut_name[i][k] = '_'; }
    lut_name[i][19] = 0; if (lut_group[i] >= N_LUT_GROUPS) lut_group[i] = 0;
}
static void luts_scan_card(void)
{
    n_luts = n_pack_luts + N_VLOG_LUTS; if (n_luts > MAXLUT) n_luts = MAXLUT;
    cube_cache_reset();                                                  /* b24: converted again in the background */
    first_gx3 = n_luts;
    root_masks_refresh();
    static char path[] = "a:\\LUT00.GX3"; static u8 hd2[16];
    for (int i = 1; i <= 16 && n_luts < MAXLUT; i++) {
        if (!(root_gx3_mask & (1u << i))) continue;
        path[6] = (char)('0' + i / 10); path[7] = (char)('0' + i % 10);
        if (p_fopen(path)) continue;
        if (p_fread(hd2, 16) == 16 && hd2[0] == 'G' && hd2[1] == 'X' && hd2[2] == '3' && hd2[3] == 'L') {
            for (int k = 0; k < 10; k++) lut_name[n_luts][k] = (char)hd2[6 + k]; lut_name[n_luts][10] = 0; if (!lut_name[n_luts][0]) { lut_name[n_luts][0] = 'L'; lut_name[n_luts][1] = 'U'; lut_name[n_luts][2] = 'T'; lut_name[n_luts][3] = 0; }
            lut_group[n_luts] = LUT_GROUP_CARD; user_lut_no[n_luts - first_gx3] = (u8)i; n_luts++; }
        p_fclose();
    }
    u32 wl; void *cube_work = p_scratch(&wl);                           /* the renderer's band buffer: free between frames */
    first_cube = n_luts; n_cubes = cube_list(cube_names, MAXCUBE, cube_work, wl); if (n_cubes < 0) n_cubes = 0;
    for (int i = 0; i < n_cubes && n_luts < MAXLUT; i++) { cube_display_name(lut_name[n_luts], cube_names[i]); lut_group[n_luts] = LUT_GROUP_CARD; n_luts++; }
    for (int i = first_gx3; i < n_luts; i++) lut_entry_check(i);
}
static void luts_rescan_card(void)                /* keeps a selected card LUT only if the same name is still there */
{
    char keep[20]; int sel = cfg.lut > first_gx3 && cfg.lut <= n_luts; keep[0] = 0;
    if (sel) for (int k = 0; k < 20; k++) keep[k] = lut_name[cfg.lut - 1][k];
    luts_scan_card();
    if (sel) { int f = 0; for (int i = first_gx3; i < n_luts && !f; i++) { int k = 0; while (k < 20 && lut_name[i][k] == keep[k] && keep[k]) k++; if (k < 20 && !keep[k] && !lut_name[i][k]) { f = i + 1; } }
        if (f != cfg.lut) feat_lut_select(f); }
}
/* b24: card .cube tables converted ONCE (per card scan) to 9x9x9 by a background step in NOVA's task (file gate, one file
 * per step, only while the menu is closed or the cursor has rested 300 ms), so scrolling the Custom list never parses a
 * file. cube_rc[] = the last cube_convert result per file (USB: symbol cube_rc; 0 ok, <0 CUBE_E_*). */
#define CUBE_CACHE 9                              /* = the free LUT slots (MAXLUT 340, pack 326 + 2 built-in + .GX3) */
static u8 cube_title_vlog[MAXCUBE];               /* 1 = TITLE mentions V-Log (set by the background converter) */
static int has_vlog(const char *t);
static u8 cube_cache[CUBE_CACHE][1641];            /* 2187 node values of 6 bits each, packed (memory: the PC-loaded build must stay below the journal) */
static void pk6(u8 *d, const u8 *t) { u32 acc = 0; int nb = 0, o = 0; for (int i = 0; i < 2187; i++) { acc |= (u32)(t[i] & 63) << nb; nb += 6; while (nb >= 8) { d[o++] = (u8)acc; acc >>= 8; nb -= 8; } } if (nb) d[o] = (u8)acc; }
static void up6(u8 *t, const u8 *d) { u32 acc = 0; int nb = 0, o = 0; for (int i = 0; i < 2187; i++) { while (nb < 6) { acc |= (u32)d[o++] << nb; nb += 8; } t[i] = (u8)(acc & 63); acc >>= 6; nb -= 6; } } static signed char cube_cache_ok[CUBE_CACHE];   /* 0 pending, 1 ok, -1 failed */
volatile int cube_rc[MAXCUBE]; static int cube_preview_only;
static void cube_cache_reset(void) { for (int i = 0; i < CUBE_CACHE; i++) cube_cache_ok[i] = 0; for (int i = 0; i < MAXCUBE; i++) cube_title_vlog[i] = 0; }
static void cube_cache_step(void)                 /* converts at most one pending file */
{
    extern int nova_fs_ok(void);
    for (int c = 0; c < n_cubes && c < CUBE_CACHE; c++) if (!cube_cache_ok[c]) {
        if (!nova_fs_ok()) return;
        char path[24], title[64]; u32 wl; void *w = p_scratch(&wl); cube_path(path, cube_names[c]); title[0] = 0;
        u8 *tab = (u8 *)w + (wl - 2560u); int rc = cube_convert(path, tab, 0, w, wl - 2560u, title);   /* table in the band buffer's tail (no BSS) */ cube_rc[c] = rc; if (rc == CUBE_OK) pk6(cube_cache[c], tab);
        cube_cache_ok[c] = rc == CUBE_OK ? 1 : -1; title[63] = 0; if (rc == CUBE_OK && has_vlog(title)) cube_title_vlog[c] = 1;
        return;
    }
}
/* any LUT as a 9x9x9 table: pack, built-in, .GX3 file or .cube file (also used by the menu's preview) */
int feat_lut_table(int idx, u8 *dst)
{
    static u8 rec[LUT_REC] FAR; u8 hd[8]; int ok = 0;
    if (idx < 0 || idx >= n_luts) return 0;
    if (idx >= first_cube && idx - first_cube < n_cubes) {              /* a .cube file: from the cache (b24), else parsed here */
        int c = idx - first_cube;
        if (c < CUBE_CACHE && cube_cache_ok[c] == 1) { up6(dst, cube_cache[c]); return 1; }
        if (cube_preview_only) return 0;                                 /* the menu preview never parses (lag on the camera) */
        char path[24]; u32 wl; void *cube_work = p_scratch(&wl); cube_path(path, cube_names[c]);
        int rc = cube_convert(path, dst, 0, cube_work, wl, 0); if (c < MAXCUBE) cube_rc[c] = rc;
        return rc == CUBE_OK;
    }
    if (idx >= n_pack_luts && idx < first_gx3) { const u8 *t = vlog_lut[idx - n_pack_luts]; for (int i = 0; i < 2187; i++) dst[i] = t[i]; return 1; }
    if (idx >= first_gx3) {                                              /* a single .GX3 file */
        static char path[] = "a:\\LUT00.GX3"; int no = user_lut_no[idx - first_gx3]; path[6] = (char)('0' + no / 10); path[7] = (char)('0' + no % 10);
        if (p_fopen(path)) return 0;
        ok = p_fread(hd, 8) == 8 && p_fread(hd, 8) == 8 && p_fread(dst, 2187) == 2187; p_fclose();
        return ok;
    }
    if (p_fopen(LUT_PATH)) return 0;
    if (!p_fseek(8u + (u32)idx * LUT_REC + 24u)) { ok = p_fread(dst, 2187) == 2187; p_fclose(); return ok; }   /* build 2: one seek, one read */
    if (p_fread(hd, 8) == 8) { ok = 1; for (int i = 0; i <= idx; i++) if (p_fread(rec, LUT_REC) != LUT_REC) { ok = 0; break; }
        if (ok) for (int i = 0; i < 2187; i++) dst[i] = rec[24 + i]; }
    p_fclose(); return ok;
}
/* ---- LUT films (build 2): a shelf film = Standard-derived neutral base (Standard tone record on every style row,
 * Standard colour family) + a film-emulation 3D LUT from NOVALUTS.BIN (Rec.709 in, the camera's own processed output),
 * blended toward the identity by Strength. The camera has ONE 3D LUT, so a film and a user Live LUT with base "Camera
 * style" are composed into one table at load time: T = userLUT(film(x)) (the film is the look, the Real Time LUT goes
 * on top, as a Lumix user expects); a V-Log-base Live LUT replaces the film (unchanged). The pack index in looks.c is
 * checked against the record name; a different NOVALUTS.BIN is searched by name. */
static u8 film_tab[2187] FAR, comp_tab[2187] FAR;
static int film_key = -1, film_ok;                    /* film_key = look * 8 + variant of film_tab */
static int name19(const char *a, const char *b) { for (int i = 0; i < 19; i++) { if (a[i] != b[i]) return 0; if (!a[i]) return 1; } return 1; }
int feat_film_lut_index(int lk, int var)              /* pack index of film lk (variant var, 0 = canonical); -1 none, -2 missing */
{
    if (lk <= 0 || lk > n_looks) return -1;
    const look *L = &looks[lk - 1]; if (L->lut < 0) return -1;
    int idx = L->lut, shift = 0;
    if (!(idx < n_pack_luts && L->lutname && name19(lut_name[idx], L->lutname))) {
        idx = -2; for (int i = 0; L->lutname && i < n_pack_luts; i++) if (name19(lut_name[i], L->lutname)) { idx = i; break; }
        if (idx < 0) return -2;
        shift = 1;                                     /* another pack: variants unreliable */
    }
    if (var > 0 && var <= L->nvar && !shift && L->var[var - 1] >= 0 && L->var[var - 1] < n_pack_luts) idx = L->var[var - 1];
    return idx;
}
int feat_film_is_lut(int lk) { return lk > 0 && lk <= n_looks && looks[lk - 1].lut >= 0; }
int feat_film_nvar(int lk) { return lk > 0 && lk <= n_looks ? looks[lk - 1].nvar : 0; }
const char *feat_film_var_name(int lk, int var) { int i = feat_film_lut_index(lk, var); return i >= 0 ? lut_name[i] : "-"; }
/* the film's table (variant var) at 100 %: for the detail screen's previews too; 1 = ok */
int feat_film_table(int lk, int var, u8 *dst) { int i = feat_film_lut_index(lk, var); return i >= 0 && feat_lut_table(i, dst); }
static int film_load(int lk, int var)
{
    int key = lk * 8 + var; if (key == film_key) return film_ok;
    film_key = key; film_ok = feat_film_table(lk, var, film_tab); return film_ok;
}
static int lutfilm_active(void) { return cfg.look > 0 && cfg.look <= n_looks && looks[cfg.look - 1].lut >= 0 && film_ok && film_key == cfg.look * 8 + cfg.film_var; }
/* tone of a LUT film for the curve previews: LUT( tune( Standard(x) ) ), Q14 in and out; tab = the film's table, s = strength */
int feat_film_curve_y(const u8 *tab, int s, int x)
{
    knots k; rec_decode(rec_standard, &k); int y = knots_at(&k, x);
    if (tone_active()) y = tune(y);
    if (y < 0) y = 0; if (y > 16384) y = 16384;
    int c16 = y * 255 / 1024;                          /* 8-bit code in Q4 */
    int a = c16 >> 4, f = c16 & 15, l0 = lut9_luma_q4(tab, a), l1 = lut9_luma_q4(tab, a < 255 ? a + 1 : 255);
    int out16 = (l0 * (16 - f) + l1 * f) >> 4;         /* Q4 code */
    out16 = c16 + (out16 - c16) * s / 100;
    return out16 * 1024 / 255;
}
/* ---- Real Time LUT model (Lumix S5 II / S9): a Live LUT = LUT + BASE + OPACITY ----
 * Base "Camera style" (pack and built-in LUTs are Rec.709 LUTs): the table goes on top of whatever Photo Style or film is
 * selected. Base "V-Log L" (default for card LUTs, a:\LUTS\*.CUB and LUTnn.GX3, as on Lumix cameras; per file in
 * NOVA.CFG): NOVA installs the V-Log L record on every style row (pstyle) and sends the composition T(node) =
 * userLUT(lift(node)) to the hardware, because the record outputs V-Log without its 12.5 % black lift while the user's
 * LUT expects real V-Log code: lift = Y' = 32 + 0.875 Y, Cb/Cr' = 128 + 0.875 (Cb/Cr - 128) (8-bit units). Opacity
 * (ui_lut_strength) blends the composed table towards "base only": the plain lift table for V-Log, identity otherwise.
 * Loading a film while a V-Log-base LUT is on replaces the base (the LUT goes off, as on Lumix when the Photo Style
 * changes); switching the LUT off puts the previous film back. */
#define MAXBASE 32
static char base_name[MAXBASE][CUBE_NAME_LEN]; static u8 base_val[MAXBASE]; static int n_base;
static int look_stash, stash_on;
int feat_lut_is_card(int idx) { return idx >= first_gx3 && idx < n_luts; }
static void card_name(int idx, char *d)          /* file name as stored in NOVA.CFG */
{
    if (idx >= first_cube && idx - first_cube < n_cubes) { const char *q = cube_names[idx - first_cube]; int k = 0; for (; q[k] && k < CUBE_NAME_LEN - 1; k++) d[k] = q[k]; d[k] = 0; return; }
    int no = user_lut_no[idx - first_gx3]; d[0] = 'L'; d[1] = 'U'; d[2] = 'T'; d[3] = (char)('0' + no / 10); d[4] = (char)('0' + no % 10); d[5] = '.'; d[6] = 'G'; d[7] = 'X'; d[8] = '3'; d[9] = 0;
}
static int name_eq(const char *a, const char *b) { while (*a && (*a | 32) == (*b | 32)) a++, b++; return !*a && !*b; }
/* b24 (D.24): on the camera a Rec.709 creative .cube (SUPERIA, TEALORNG) looked flat: card LUTs defaulted to base V-Log,
 * i.e. the cube was sampled at the V-Log-lifted points although the camera feeds it its normal (Photo Style) picture.
 * Default now: camera style, unless the file name contains VLOG / V-LOG / V709 / VLG, or its TITLE line mentions V-Log
 * (known after its first conversion). The per-LUT base switch is unchanged and still stored in NOVA.CFG. */
static int has_vlog(const char *t)
{
    for (int i = 0; t[i]; i++) {
        char a = (char)(t[i] | 0x20), b = (char)(t[i + 1] | 0x20);
        if (a == 'v' && (b == 'l' || ((t[i + 1] == '-' || t[i + 1] == ' ' || t[i + 1] == '_') && (t[i + 2] | 0x20) == 'l')) && t[i + 1]) {
            const char *q = t + i + (b == 'l' ? 1 : 2);
            if (((q[1] | 0x20) == 'o' && (q[2] | 0x20) == 'g') || (q[1] | 0x20) == 'g') return 1; }
        if (a == 'v' && t[i + 1] == '7' && t[i + 2] == '0' && t[i + 3] == '9') return 1;
    }
    return 0;
}
static int card_vlog_hint(int idx, const char *name)
{
    if (has_vlog(name)) return 1;
    if (idx >= first_cube && idx - first_cube < n_cubes && cube_title_vlog[idx - first_cube]) return 1;
    return 0;
}
int feat_lut_base(int idx)                       /* 1 = V-Log L, 0 = camera style */
{
    if (!feat_lut_is_card(idx)) return 0;
    char n[CUBE_NAME_LEN]; card_name(idx, n);
    for (int i = 0; i < n_base; i++) if (name_eq(base_name[i], n)) return base_val[i];
    return card_vlog_hint(idx, n);                /* b24: default = camera style unless the name / TITLE says V-Log */
}
static void base_store(const char *n, int v)
{
    int i = 0; while (i < n_base && !name_eq(base_name[i], n)) i++;
    if (i == n_base) { if (n_base >= MAXBASE) return; n_base++; }
    int k = 0; for (; n[k] && k < CUBE_NAME_LEN - 1; k++) base_name[i][k] = n[k]; base_name[i][k] = 0; base_val[i] = (u8)(v ? 1 : 0);
}
static int lut_vbase(void) { return cfg.lut > 0 && cfg.lut <= n_luts && feat_lut_base(cfg.lut - 1); }
/* bilinear-in-each-axis (trilinear) sample of a 9x9x9 table at 8-bit YCbCr (y, cb, cr) given in Q8 */
static int lat(int v8q, int *f)                  /* lattice cell of a Q8 8-bit value: nodes at 0,32,..,224,255 */
{
    if (v8q >= 224 << 8) { *f = ((v8q - (224 << 8)) * 256 / 31) >> 8; if (*f > 256) *f = 256; return 7; }
    if (v8q < 0) { *f = 0; return 0; }
    *f = (v8q & ((32 << 8) - 1)) >> 5; return v8q >> 13;
}
static void resample_lift(const u8 *src, u8 *dst)   /* dst(node) = src(lift(node)), integer trilinear */
{
    for (int iy = 0, i = 0; iy < 9; iy++) for (int ib = 0; ib < 9; ib++) for (int ir = 0; ir < 9; ir++, i += 3) {
        int y = iy * 32 > 255 ? 255 : iy * 32, cb = ib * 32 > 255 ? 255 : ib * 32, cr = ir * 32 > 255 ? 255 : ir * 32;
        int fy, fb, fr, ky = lat((32 << 8) + y * 224, &fy), kb = lat((128 << 8) + (cb - 128) * 224, &fb), kr = lat((128 << 8) + (cr - 128) * 224, &fr);
        for (int c = 0; c < 3; c++) { int acc = 0;
            for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) for (int d = 0; d < 2; d++) {
                int w = (a ? fy : 256 - fy) * (b ? fb : 256 - fb) * (d ? fr : 256 - fr);                /* <= 2^24 */
                if (w) acc += w * src[(((ky + a) * 9 + kb + b) * 9 + kr + d) * 3 + c]; }                 /* <= 63 * 2^24 < 2^31 */
            dst[i + c] = (u8)((acc + (1 << 23)) >> 24); }
    }
}
/* the table that goes to the hardware for LUT idx before opacity: base applied (V-Log: composed with the lift) */
int feat_lut_hw_table(int idx, u8 *dst)
{
    int vb = feat_lut_base(idx);
    if (vb && idx >= first_cube && idx - first_cube < n_cubes && !cube_preview_only) {   /* .cube: sampled at the lifted points directly (not in the preview) */
        char path[24]; u32 wl; void *cube_work = p_scratch(&wl); cube_path(path, cube_names[idx - first_cube]);
        int rc = cube_convert(path, dst, CUBE_VLOG_LIFT, cube_work, wl, 0); cube_rc[idx - first_cube] = rc; return rc == CUBE_OK;
    }
    if (!vb) return feat_lut_table(idx, dst);
    u32 wl; u8 *raw = (u8 *)p_scratch(&wl);                              /* the band buffer: free between menu frames */
    if (!feat_lut_table(idx, raw)) return 0;
    resample_lift(raw, dst); return 1;
}
static int lut_loaded_base = -1;
static int lut_load(int idx)
{
    int vb = feat_lut_base(idx);
    if (idx == lut_loaded && vb == lut_loaded_base) return 1;
    int ok = feat_lut_hw_table(idx, lut_tab); lut_loaded = ok ? idx : -1; lut_loaded_base = vb; return ok;
}
/* Live LUT opacity (ui_lut_strength, 0..100, menu.h): blend the table towards "base only" before packing. With the flags
 * byte 0x07 the hardware outputs node values absolutely, so "camera style" is the absolute identity: node (iy, icb, icr)
 * = {8*iy, 8*icb, 8*icr} clipped to 63 (lut3d.h); "V-Log" is the plain lift table. Integer maths only. */
static u8 lut_mix[2187] FAR;
static void lut_blend(const u8 *src, u8 *dst, int s, int vbase)
{
    if (s < 0) s = 0; if (s > 100) s = 100;
    const u8 *lift = vlog_lut[VLOG_LIFT];
    for (int iy = 0, i = 0; iy < 9; iy++) for (int ib = 0; ib < 9; ib++) for (int ir = 0; ir < 9; ir++, i += 3) {
        int id[3] = { iy * 8 > 63 ? 63 : iy * 8, ib * 8 > 63 ? 63 : ib * 8, ir * 8 > 63 ? 63 : ir * 8 };
        for (int c = 0; c < 3; c++) { int t = vbase ? lift[i + c] : id[c], v = t + ((int)src[i + c] - t) * s / 100; dst[i + c] = (u8)(v < 0 ? 0 : v > 63 ? 63 : v); }
    }
}
/* the menu's preview: composed table at the current opacity (returns the base: the menu then feeds the chart through
 * the V-Log curve first) */
int feat_lut_preview(int idx, u8 *dst)
{
    cube_preview_only = 1; int ok = feat_lut_hw_table(idx, dst); cube_preview_only = 0;
    if (!ok) return -1;
    int vb = feat_lut_base(idx); lut_blend(dst, dst, ui_lut_strength, vb); return vb;   /* element-wise: in place is fine */
}
/* select a Live LUT (1-based, 0 = off) with the base rules above; also used for the base switch of a card LUT */
void feat_lut_select(int lut1)
{
    int was = lut_vbase();
    cfg.lut = lut1 < 0 || lut1 > n_luts ? 0 : lut1;
    int now = lut_vbase();
    if (now && !was) { look_stash = cfg.look; stash_on = 1; cfg.look = 0; }            /* the V-Log base replaces the film */
    if (!now && was && stash_on) { cfg.look = look_stash; stash_on = 0; }             /* LUT off: the previous film comes back */
    feat_apply_look();                                                                /* curve + colour, then the engine plan */
}
void feat_lut_set_base(int idx, int vlog)
{
    if (!feat_lut_is_card(idx)) return;
    int active = cfg.lut == idx + 1; char n[CUBE_NAME_LEN]; card_name(idx, n);
    if (active) feat_lut_select(0);
    base_store(n, vlog);
    if (active) feat_lut_select(idx + 1);
}
/* a film is about to be loaded from the shelf: a V-Log-base LUT goes off (the film replaces the base) */
const u8 *feat_vlog_preview(void) { return vlog_preview; }
void feat_film_loading(void) { if (lut_vbase()) { cfg.lut = 0; stash_on = 0; } grain_session = 1; cfg.film_var = 0; }
/* V-Log L films load their companion LUT automatically (built-in tables, vlogluts.h): "V-Log L" -> V-Gamut,
 * "V-Log L (709 colour)" -> black lift; look files from the card whose name starts with "VLogL" -> lift (V-Gamut if the
 * name contains "VG"). The user's own LUT choice is put back when a film without a companion is loaded. */
static int pfx(const char *s, const char *w) { while (*w) if (*s++ != *w++) return 0; return 1; }
static int has_sub(const char *s, const char *w) { for (; *s; s++) if (pfx(s, w)) return 1; return 0; }
int feat_vlog_companion(int lk)
{
    if (lk <= 0 || lk > look_count()) return -1;
    const char *n = look_get(lk)->name;
    if (lk <= n_looks) { if (pfx(n, "V-Log L (709")) return VLOG_LIFT; if (pfx(n, "V-Log L") && !n[7]) return VLOG_VGO; if (pfx(n, "C-Log 1")) return CLOG1_LIFT; return -1; }
    if (pfx(n, "VLogL")) return has_sub(n, "VG") ? VLOG_VGO : VLOG_LIFT;
    return -1;
}
static int auto_look, auto_lut, lut_before, boot_comp_off;
static int byp_look, byp_lut;                                            /* home AF/AE shortcut: saved look + LUT pair */
int feat_looks_can_restore(void) { return (byp_look > 0 && byp_look <= look_count()) || (byp_lut > 0 && byp_lut <= n_luts); }
int feat_looks_toggle(int defer)
{
    if (cfg.look || cfg.lut) {
        byp_look = cfg.look; byp_lut = cfg.lut;
        cfg.look = 0; cfg.lut = 0; stash_on = 0; auto_look = 0; auto_lut = 0;
        if (defer) feat_look_defer(); else feat_apply_look();
        return 0;
    }
    if (!feat_looks_can_restore()) return -1;
    cfg.look = (byp_look > 0 && byp_look <= look_count()) ? byp_look : 0;
    cfg.lut  = (byp_lut > 0 && byp_lut <= n_luts) ? byp_lut : 0;
    stash_on = 0;
    int comp = feat_vlog_companion(cfg.look);
    if (comp >= 0) { auto_look = cfg.look; auto_lut = (cfg.lut == n_pack_luts + comp + 1) ? cfg.lut : -1; } else { auto_look = 0; auto_lut = 0; }
    if (defer) feat_look_defer(); else feat_apply_look();
    return 1;
}
static void companion_lut(void)
{
    int comp = feat_vlog_companion(cfg.look);
    if (comp >= 0) {
        if (auto_look != cfg.look) {                                     /* a V-Log film was just loaded */
            if (!auto_look) lut_before = cfg.lut;                        /* the user's own choice (kept across V-Log films) */
            cfg.lut = n_pack_luts + comp + 1; auto_lut = cfg.lut; auto_look = cfg.look;
        }                                                                /* same film again (tuning): leave the LUT as it is */
    } else if (auto_look) { if (cfg.lut == auto_lut) cfg.lut = lut_before; auto_look = 0; auto_lut = 0; }
}
void feat_apply_engine(void)
{
    int want_lut = cfg.lut > 0 && cfg.lut <= n_luts, have_look = cfg.look > 0 && cfg.look <= look_count();
    int want_tone = cfg.live && (have_look || tone_active()), want_sat = cfg.live && cfg.look_sat, want_tex = cfg.texture > 0 && cfg.texture <= 3;
    if (want_lut && !lut_load(cfg.lut - 1)) { want_lut = 0; cfg.lut = 0; set_status("Could not read that LUT (file missing or not a 3D .cube)"); }
    int want_film = lutfilm_active() && !lut_vbase();
    int want_hsl_l = hsl_luma_active();
    int fab = 0, fgm = 0;
    if (film_wb_on && want_film && cfg.look <= n_looks) {
        film_wb_of(cfg.look, &fab, &fgm);
        fab = (fab * cfg.look_strength + (fab >= 0 ? 50 : -50)) / 100;
        fgm = (fgm * cfg.look_strength + (fgm >= 0 ? 50 : -50)) / 100;
    }
    int ab = fab + wb_shift_ab; if (ab < -15) ab = -15; if (ab > 15) ab = 15;
    int gm = fgm + wb_shift_gm; if (gm < -15) gm = -15; if (gm > 15) gm = 15;
    int want_wb = (ab != 0 || gm != 0);
    if (!want_lut && !want_film && !want_hsl_l && !want_tone && !want_sat && !want_tex && !want_wb) { cur_plan = 0; return; }
    plan *p = &plans[plan_idx ^= 1];                                      /* the block the hook is not looking at */
    p->lut_on = (u8)(want_lut || want_film || want_hsl_l); p->lut_flags = 7;      /* absolute output: with 0x05 the camera applies only the chroma part (hardware result) */ p->tone_on = (u8)want_tone; p->sat_on = (u8)want_sat;
    p->texture = (u8)(want_tex ? cfg.texture : 0);
    p->wb_on = (u8)want_wb; p->wb_r = (short)(100 + 2 * ab - gm); p->wb_g = (short)(100 + gm); p->wb_b = (short)(100 - 2 * ab - gm);
    p->sat = 100 + cfg.look_sat;
    if (want_tone) { g_tune = tone_active(); rec_blend(rec_standard, have_look ? look_get(cfg.look)->rec : rec_standard, have_look ? cfg.look_strength : 0, p->rec); g_tune = 0; }
    if (want_film) {                                                      /* film at its strength, then the user's camera-style LUT at its opacity on top */
        lut9_strength(film_tab, comp_tab, cfg.look_strength);
        if (want_lut) { lut_blend(lut_tab, lut_mix, ui_lut_strength, 0); lut9_compose(comp_tab, lut_mix, comp_tab); }
        if (want_hsl_l) lut9_apply_hsl_luma(comp_tab, cm_l);
        lut3d_pack(p->packed, comp_tab); p->serial = ++lut_serial;
    } else if (want_lut) {
        lut_blend(lut_tab, lut_mix, ui_lut_strength, lut_vbase());
        if (want_hsl_l) lut9_apply_hsl_luma(lut_mix, cm_l);
        lut3d_pack(p->packed, lut_mix); p->serial = ++lut_serial;
    } else if (want_hsl_l) {
        lut9_identity(lut_mix);
        lut9_apply_hsl_luma(lut_mix, cm_l);
        lut3d_pack(p->packed, lut_mix); p->serial = ++lut_serial;
    }
    cur_plan = p;                                                         /* single-word publish */
    if (!p_ip_hook(1)) { cur_plan = 0; set_status("Image-engine hook site not as expected: live features off"); }
}
/* the table the camera gets now (film + Live LUT composed), for previews and the tests; 1 = a table is active */
int feat_hw_table(u8 *dst)
{
    const plan *p = cur_plan; if (!p || !p->lut_on) return 0;
    if (lutfilm_active() && !lut_vbase()) { for (int i = 0; i < 2187; i++) dst[i] = comp_tab[i]; return 1; }
    for (int i = 0; i < 2187; i++) dst[i] = lut_mix[i]; return 1;
}
/* ---------- camera UI theme (theme.c): recolours the camera's own menus through its palette copies and re-points button
 * plates and tab icons to flat versions read from the card (THEME_UI.BIN). Data only, restored exactly when switched off. ---------- */
int p_theme(int on);
void feat_apply_camui(void)
{
    int r = p_theme(cfg.cam_accent);
    if (cfg.cam_accent && r < 0) { cfg.cam_accent = 0; set_status("Theme not applied (THEME2UI.BIN / THEMEDCW.BIN missing or firmware differs)"); }
    else set_status(cfg.cam_accent ? "Camera theme on: open a camera menu to see it" : "Camera theme off");
}
/* ---------- native integration ---------- */
void feat_apply_native(void)
{
    int r = p_cinelike(cfg.cinelike);
    if (cfg.cinelike && r < 0) { static char m[64] = "Could not add Cinelike to the camera menu (code -0)"; m[49] = (char)('0' + (-r) % 10); cfg.cinelike = 0; set_status(m); }   /* b20: code shown (native.c cinelike_enable) */
    else { int nm = pstyle_names_enable(cfg.cinelike);                 /* the firmware's own "Cinelike D" / "Cinelike V" strings and icons */
        set_status(cfg.cinelike ? (nm < 0 ? "Cinelike D / V added to Photo Style (names not available)" : "Cinelike D / V added to Photo Style") : "Photo Style menu back to stock"); }
    if (p_touch_enable(cfg.touch) < 0) { cfg.touch = 0; set_status("Touch hook site not as expected"); }
}
/* ---------- HUD elements ----------
 * Every live-view overlay is a HUD element (hud.c, wired up in ovl.c): a small sprite that the present hook composites
 * into the firmware's frames in free areas only. The functions below draw one element's content with the gfx renderer
 * into the current target (g_target on the element's sprite), in LOCAL coordinates (0,0 = top left of the sprite);
 * ovl.c converts the result to the OSD word format. Also used by host/sim.c for previews. */
static char note_txt[80]; static u32 note_until;
void feat_note(const char *m, u32 ms) { int i = 0; while (m[i] && i < 78) { note_txt[i] = m[i]; i++; } note_txt[i] = 0; note_until = p_ticks() + (ms < 1200 ? 1200 : ms); if (!note_until) note_until = 1; }
/* ---------- start-up indicator (phase 3): cfg.splash 0 Off, 1 LED, 2 Screen, 3 LED + Screen (default) ----------
 * Screen: the HUD chip (the only way NOVA draws while the firmware owns the screen) shows "NOVA" with three progress dots
 * while NOVA brings itself up (HUD, settings, hooks, features), then a check mark "NOVA ready" for 2.5 s, then it fades out
 * (0.5 s) and is gone. LED: indicator_set 0x243c2e id 1 = the top status lamp (b18, verified on the camera): short blinks
 * while NOVA initialises, on for 0.6 s when it is done, then the previous state is put back. Nothing is shown while NOVA
 * waits for the camera (its settings are not read yet, so "Off" could not be honoured) and nothing in a skipped start. */
#define BC_READY_MS 2500
#define BC_FADE_MS 500
static int bc_state, bc_steps; static u32 bc_t0;          /* 0 none, 1 progress, 2 ready (+ fade) */
/* b19: on the camera the HUD composes nothing until its hook is live (bring-up, ~5 s after power-on), and the b18 chip
 * window (600..3700 ms after INIT) was over before the first composed frame. The chip now waits for the compositor:
 * "starting" only while presents are being composed; "ready" timed from the first composed present after RUNNING
 * (at most BC_WAIT_MS of waiting: a HUD that never composes, e.g. a start in playback, shows no chip at all). */
#define BC_WAIT_MS 3000
static u32 bc_p0, bc_run;
static int bc_hud_live(void) { return hud_installed() && hud_get_stats()->presents != bc_p0; }
static int led_on, led_prev = -1, led_phase; static u32 led_t0, led_until;
volatile u32 led_log[4];                                   /* calls, last state, restores, (emu) */
static void led_set(int on)
{
    /* b18: the TOP status lamp is indicator id 1 (verified on the camera, 21 Nov 2026); id 0 gives no visible light while
     * id 1 has priority, id 2 is not driven (front lamp candidate). 0x243bd0 state array 0x1d7ce21: [0..3] lamp states,
     * [4] saved id-0 state, [5] id-1 override flag; id 1 non-zero saves and clears id 0, id 1 = 0 restores it. */
    if (led_prev < 0) { int pv = p_peek8(0x1d7ce21 + 1); led_prev = pv <= 5 ? pv : 0; }   /* the firmware's cached state of id 1 */
    p_call(0x243c2eu | 1, 1, on ? 1u : (u32)led_prev, 0, 0); led_on = on; led_log[0]++; led_log[1] = (u32)on;
}
static void led_restore(void) { if (led_prev >= 0) { p_call(0x243c2eu | 1, 1, (u32)led_prev, 0, 0); led_log[2]++; } led_on = 0; led_prev = -1; led_phase = 0; }
static int ind_led(void) { return cfg.splash == 1 || cfg.splash == 3; }
static int ind_screen(void) { return cfg.splash >= 2; }
void boot_led(int stage)
{
    u32 now = p_ticks();
    if (stage == NB_INIT) { bc_state = 1; bc_steps = 0; bc_t0 = now; bc_p0 = hud_get_stats()->presents; return; }        /* settings are not loaded yet: the mode is decided at the first step */
    if (stage == NB_RUNNING) {
        bc_steps = 3; bc_state = 2; bc_t0 = 0; bc_run = now;
        if (ind_led()) { led_set(1); led_phase = 3; led_t0 = now; }   /* b18: 3 blinks + 0.8 s on, timed from NOVA's main loop */
        return;
    }
}
void boot_progress(int step)                               /* fw.c nova_bringup: 1 HUD + settings, 2 hooks, 3 features */
{
    bc_steps = step;
    if (step == 1 && ind_led()) { led_phase = 1; led_t0 = p_ticks(); }
}
void boot_led_tick(u32 now)
{
    if (led_phase == 1) { int on = ((now - led_t0) % 500) < 120; if (on != led_on) led_set(on); }   /* blink while initialising */
    else if (led_phase == 2 && (int)(now - led_until) >= 0) led_restore();
    else if (led_phase == 3) {            /* b18: on hardware the bring-up blinks never showed: boot_led_tick only runs in the
                                             90 ms boot_pump windows while the bring-up works for seconds. The visible
                                             sequence is now played after it, from the main loop (ticks every 16-30 ms):
                                             3 x (150 ms on, 150 ms off), then on for 800 ms, then the previous state. */
        u32 t = now - led_t0; int on = t < 900 ? (t % 300) < 150 : 1;
        if (t >= 1700) led_restore(); else if (on != led_on) led_set(on);
    }
}
void feat_splash(u32 now) { (void)now; }                     /* the start-up chip is the indicator now (boot_led) */
int feat_boot_chip_pending(void) { return bc_state && ind_screen(); }   /* b19: keeps the HUD installed while the chip waits for it */
int feat_boot_chip(int *kind, int *alpha)                  /* 0 = nothing; kind 5 progress (alpha = animation phase), 6 ready */
{
    if (!bc_state || !ind_screen()) return 0;
    u32 now = p_ticks();
    if (bc_state == 1) { if (!bc_hud_live()) return 0; *kind = 5; *alpha = (int)((now / 120) % 6); return 1; }
    if (!bc_t0) {                                          /* ready: wait for a composing HUD, at most BC_WAIT_MS */
        if (bc_hud_live()) bc_t0 = now ? now : 1;
        else { if (now - bc_run >= BC_WAIT_MS) bc_state = 0; return 0; }
    }
    u32 el = now - bc_t0;
    if (el >= BC_READY_MS + BC_FADE_MS) { bc_state = 0; return 0; }
    *kind = 6; *alpha = el <= BC_READY_MS ? 255 : 255 - (int)((el - BC_READY_MS) * 255 / BC_FADE_MS);
    *alpha &= ~15; return 1;                               /* 16 fade steps: each one redraws the chip once */
}
/* chip text: start-up message, then messages while the menu is closed, then the active look */
int feat_sscan_text(char *b);
int feat_chip_text(char *b)
{
    const char *const end = b + FEAT_CHIP_TEXT;
    u32 now = p_ticks(); b[0] = 0;
    { int k, a; if (feat_boot_chip(&k, &a)) {
        if (k == 5) { s_catn(b, tr("NOVA"), end); b[4] = (char)('0' + bc_steps); b[5] = (char)('a' + a); b[6] = 0; return 5; }   /* hidden chars: redraw per step / frame */
        s_catn(b, tr("NOVA ready"), end);                        /* the HUD chip slot is 176 px wide: no room for a hint */
        return 6 | (a << 8); } }
    if (note_until && (int)(now - note_until) < 0) { s_catn(b, note_txt, end); return 3; }
    note_until = 0;
    if (livend_hud_text(b)) return 1;
    if (snap_hud_text(b)) return 1;
    if (cfg.hud && cfg.sscan) { feat_sscan_text(b); if (cfg.look) { s_catn(b, "  ·  ", end); s_catn(b, look_get(cfg.look)->name, end); } return 1; }   /* Synchro Scan first: the camera shows the standard Tv */
    if (cfg.hud && (cfg.look || (cfg.lut > 0 && cfg.lut <= n_luts) || tone_active() || cfg.rec_limit_off)) {
        s_catn(b, cfg.look ? look_get(cfg.look)->name : (tone_active() ? "Tone" : ""), end); if (cfg.look && tone_active()) s_catn(b, tr(" +tone"), end);
        if (cfg.lut > 0 && cfg.lut <= n_luts) { if (b[0]) s_catn(b, "  ·  ", end); s_catn(b, tr("LUT "), end); s_catn(b, lut_name[cfg.lut - 1], end); }
        if (cfg.rec_limit_off) s_catn(b, b[0] ? "  ·  no limit" : "No limit", end);
        return 1;
    }
    return 0;
}
static void chip_alpha(int w, int h, int a)               /* fade: scale the alpha of every pixel of the chip sprite */
{
    int y0, y1; g_clip(0, 0, w, h); if (!g_rows(&y0, &y1)) return;
    for (int y = y0; y < y1; y++) { u32 *r = g_row(y); for (int x = 0; x < w; x++) { u32 c = r[x], al = (c >> 24) * (u32)a / 255; r[x] = (c & 0xffffff) | al << 24; } }
}
void feat_draw_chip(int w, int h, const char *b, int kind)
{
    g_clear(0); g_clip(0, 0, w, h);
    int y = (h - 24) / 2, k = kind & 0xff;
    if (k == 5) {                                          /* NOVA  ● ● ○  starting */
        int steps = b[4] - '0', ph = b[5] - 'a', tx = 12;
        const char *st = tr("starting"); int sw = g_text_w(&F_XS, st), tw = 12 + g_textb_w(&F_SM, "NOVA", 48) + 10 + 3 * 13 + 6 + sw + 12;
        if (tw > w) { tw -= sw + 6; st = ""; }                 /* a long translation: the dots alone */
        int ox = (w - tw) / 2; tx += ox;                      /* b19: centred in the slot (the slot is at top centre) */
        g_rrect(ox, y, tw, 24, 12, RGBA(16,16,19,235)); g_rframe(ox, y, tw, 24, 12, 1, ALPHA(T.accent, 110));
        tx += g_textb(&F_SM, tx, y + 17, "NOVA", T.accent, 48) + 10;
        for (int i = 0; i < 3; i++) { int cx = (tx + 4 + i * 13) << 8, cy = (y + 12) << 8;
            if (i < steps) g_disc(cx, cy, 4 << 8, T.accent);
            else if (i == steps) { int pulse = ph < 3 ? ph : 6 - ph; g_disc(cx, cy, (3 << 8) + pulse * 48, ALPHA(T.accent, 110 + pulse * 45)); }
            else g_ring(cx, cy, 4 << 8, 1 << 8, T.dim); }
        tx += 3 * 13 + 6; g_text(&F_XS, tx, y + 4, st, T.dim);
        g_noclip(); return;
    }
    if (k == 6) {                                          /* ✓ NOVA ready · hold MENU, then fading out */
        int a = (kind >> 8) & 0xff, tw = 34 + g_text_w(&F_SMALL, b) + 12; if (tw > w) tw = w;
        int ox = (w - tw) / 2;                                /* b19: centred in the slot */
        g_rrect(ox, y, tw, 24, 12, RGBA(16,16,19,235));
        g_disc((ox + 14) << 8, (y + 12) << 8, 8 << 8, T.ok);
        g_line8((ox + 10) << 8, (y + 12) << 8, (ox + 13) << 8, (y + 15) << 8, 2 << 8, RGB(10,30,16)); g_line8((ox + 13) << 8, (y + 15) << 8, (ox + 18) << 8, (y + 9) << 8, 2 << 8, RGB(10,30,16));
        g_textb_fit(&F_SMALL, ox + 30, y + 18, b, T.text, 0, w - ox - 30 - 8);
        if (a < 255) chip_alpha(w, h, a);
        g_noclip(); return;
    }
    int tw = g_text_w(&F_SMALL, b) + 36; if (tw > w) tw = w;
    g_rrect(0, y, tw, 24, 12, RGBA(16,16,19,kind == 2 ? 235 : 215));
    g_rrect(8, y + 8, 8, 8, 4, kind == 3 ? T.warn : T.accent);
    int tx = 24;
    g_textb_fit(&F_SMALL, tx, y + 18, b, T.text, 0, w - tx - 8);   /* cut with an ellipsis */
    g_noclip();
}
/* frame guides: aspect ratio as w:h (index cfg.guides) */
static const u32 GUIDE_COL[] = { RGB(255,255,255), RGB(255,196,0), RGB(255,60,60), RGB(60,220,120), RGB(60,200,255) };
static const struct { int w, h; } GUIDE[] = { {0,0}, {2390,1000}, {2000,1000}, {1850,1000}, {16,9}, {4,3}, {1,1}, {4,5}, {9,16} };
u32 feat_guide_colour(void) { return GUIDE_COL[cfg.guide_color < 0 || cfg.guide_color > 4 ? 0 : cfg.guide_color]; }
/* guide lines inside the picture rect (x0,y0)-(x1,y1): returns 1 = two horizontal lines at *a, *b (letterbox),
 * 2 = two vertical lines at x *a, *b (pillarbox), 0 = none */
int feat_guide_lines(int x0, int y0, int x1, int y1, int *a, int *b)
{
    if (cfg.guides <= 0 || cfg.guides > 8) return 0;
    int gw = GUIDE[cfg.guides].w, gh = GUIDE[cfg.guides].h, lw = x1 - x0, lh = y1 - y0, h = lw * gh / gw;
    if (h < lh - 2) { int y = y0 + (lh - h) / 2; *a = y; *b = y + h - 2; return 1; }
    int w = lh * gw / gh; if (w >= lw - 2) return 0;
    int x = x0 + (lw - w) / 2; *a = x; *b = x + w - 2; return 2;
}
/* ---------- tools ---------- */
#ifdef NOVA_TEST
void feat_screenshot(void)
{
    /* 24-bit BMP of the camera's OSD plane as currently shown (written by the platform layer on the camera) */
    extern int p_screenshot(void);
    int n = p_screenshot();
    static char b[40]; b[0] = 0; s_cat(b, n >= 0 ? "Saved NOVA" : "Screenshot failed"); if (n >= 0) { fmt_int(b + 10, n); s_cat(b, ".BMP"); }
    menu_toast(b, 1500);
}
#endif

/* ---------- settings: NOVA.CFG, saved automatically (slim phase 2) ----------
 * Every user setting of both menus is one "key=value" line (human readable; unknown keys are ignored; a value outside the
 * key's range falls back to that key's default; a damaged file means defaults). Written by NOVA's task only:
 *   - 2 s after the last change has settled (the serialised text is hashed every 500 ms; equal hash = no write),
 *   - never while a NOVA / S9 menu is open or a firmware screen is handed over, never while recording, never within 4 s
 *     of a half / full shutter press (the camera may still be writing the picture), only on the shooting screen (app 1),
 *     never in a skipped or safe start;
 *   - safely: the text goes to NOVA.NEW first and is read back, then NOVA.CFG is rewritten and read back, then NOVA.NEW is
 *     removed. A v2 file must end with the line "end": a cut-off file is rejected and NOVA.NEW (if valid) is used instead.
 * What is re-applied at start-up: feat_boot_apply() below. */
#define CFG_ITEMS(X) X(look,0,400) X(look_strength,0,100) X(look_sat,-100,60) X(look_colour,0,1) X(rec_limit_off,0,1) X(guides,0,8) X(guide_color,0,4) X(guide_dim,0,5) \
    X(safe,0,2) X(theme,0,3) X(opacity,60,100) X(open_combo,0,2) \
    X(t_contrast,-50,50) X(t_shadows,-50,50) X(t_highlights,-50,50) X(t_black,0,30) X(t_white,0,30) X(t_mid,-50,50) X(hud,0,1) X(splash,0,3) X(rec_frame2,0,1) \
    X(cm_s0,-100,100) X(cm_s1,-100,100) X(cm_s2,-100,100) X(cm_s3,-100,100) X(cm_s4,-100,100) X(cm_s5,-100,100) X(cm_s6,-100,100) X(cm_s7,-100,100) \
    X(film_var,0,4) X(grain,0,4) X(grain_type,0,1) X(lmonod,0,1) X(sscan_hz,2400,100000) X(cm_h0,-24,24) X(cm_h1,-24,24) X(cm_h2,-24,24) X(cm_h3,-24,24) X(cm_h4,-24,24) X(cm_h5,-24,24) X(cm_h6,-24,24) X(cm_h7,-24,24) \
    X(lut,0,MAXLUT) X(live,0,1) X(texture,0,3) X(cinelike,0,1) X(alc_off,0,1) X(ecm,0,1) X(cam_accent,0,5) \
    X(vq,0,8) X(br4k,0,3) X(open_gate,0,1) X(c24,0,4) X(sscan,0,1) X(lang,0,NOVA_LANG_MAX)
extern int og_uv; void og_uv_changed(void);
/* settings that are not fields of cfg: {key, variable, min, max, default} */
#define EXTRA_ITEMS(X) X(touch_ctl, menu_touch_on, 0, 1, 1) X(og_uv, og_uv, 0, 1, 0) X(webcam_hud, ucam_hud_on, 0, 1, 0) \
    X(film_wb, film_wb_on, 0, 1, 1) X(wb_ab, wb_shift_ab, -12, 12, 0) X(wb_gm, wb_shift_gm, -12, 12, 0) X(live_nd, live_nd, 0, 5, 0) X(live_nd_auto, live_nd_auto, 0, 1, 0) X(snap_on, snap_on, 0, 1, 0) X(snap_slot, snap_slot, 0, 5, 2) X(snap_hud, snap_hud, 0, 1, 1) X(snap_fullpress, snap_fullpress, 0, 1, 0) \
    X(cm_l0, cm_l[0], -50, 50, 0) X(cm_l1, cm_l[1], -50, 50, 0) X(cm_l2, cm_l[2], -50, 50, 0) X(cm_l3, cm_l[3], -50, 50, 0) \
    X(cm_l4, cm_l[4], -50, 50, 0) X(cm_l5, cm_l[5], -50, 50, 0) X(cm_l6, cm_l[6], -50, 50, 0) X(cm_l7, cm_l[7], -50, 50, 0) \
    X(still_border, still_border, 0, 6, 0) X(still_date, still_date, 0, 3, 0) X(still_date_style, still_date_style, 0, 2, 0) \
    X(still_glow, still_glow, 0, 3, 0) X(still_glow_str, still_glow_str, 0, 2, 1)
static config cfg_def;                                    /* the defaults, for out-of-range values */
void feat_defaults(void)
{
    p_memset(&cfg, 0, sizeof cfg);
    p_memset(film_fav, 0, sizeof film_fav); film_fav0 = 0; n_lut_fav = 0; n_rec = 0;   /* favourites + recent start empty */
    cfg.look_strength = 100; cfg.look_colour = 1; auto_look = auto_lut = 0; boot_comp_off = 0; byp_look = byp_lut = 0; stash_on = 0; cfg.opacity = 100; cfg.guide_color = 0; cfg.guide_dim = 2; cfg.hud = 1; cfg.splash = 3; cfg.sscan_hz = 5000;
    cfg.touch = 1;    /* touch pass (night 4): the touch hook is installed by default (not stored in NOVA.CFG); Interface > Touch control (menu_touch_on) only makes the menus ignore taps, the hook stays so nothing leaks to the camera */
    g9p_defaults();   /* G9P */
    p_memcpy(&cfg_def, &cfg, sizeof cfg);
#define X(k, var, lo, hi, def) var = def;
    EXTRA_ITEMS(X)
#undef X
}
char nova_scratch[NOVA_SCRATCH] __attribute__((aligned(4)));
static const char CFG_PATH[] = "a:\\NOVA.CFG", NEW_PATH[] = "a:\\NOVA.NEW";
static const char CFG_HEAD[] = "# NOVA settings v2: written by NOVA automatically. One key per line; unknown keys are ignored; delete the file for defaults.\n";
static u32 fnv(const char *b, int n) { u32 h = 0x811c9dc5u; for (int i = 0; i < n; i++) h = (h ^ (u8)b[i]) * 0x01000193u; return h; }
static char *put_kv(char *p, const char *k, int v) { p = s_cat_raw(p, k); *p++ = '='; p += fmt_int(p, v); *p++ = '\n'; *p = 0; return p; }
static int cfg_serialize(char *buf)
{
    char *p = buf; *p = 0; p = s_cat_raw(p, CFG_HEAD);
    int lut_saved = cfg.lut;
    int auto_active = (auto_look && cfg.lut == auto_lut);
    int comp_off = (auto_look && !auto_active && cfg.lut == 0);
    if (auto_active) cfg.lut = 0;   /* b28: only omit the companion LUT when it is still the auto-loaded one */
#define X(n, lo, hi) p = put_kv(p, #n, cfg.n);
    CFG_ITEMS(X)
    G9P_CFG_ITEMS(X)   /* G9P */
#undef X
#define X(k, var, lo, hi, def) p = put_kv(p, #k, var);
    EXTRA_ITEMS(X)
#undef X
    if (cfg.lut > 0 && cfg.lut <= n_luts) { p = s_cat_raw(p, "lutname="); p = s_cat_raw(p, lut_name[cfg.lut - 1]); *p++ = '\n'; *p = 0; }   /* the LUT list depends on the card: found again by name */
    { static const char H[] = "0123456789ABCDEF";                    /* favourites: film bitfield + LUT names, before the (guarded) base lines */
      if (film_fav0) { p = s_cat_raw(p, "favfilm0=1\n"); }
      p = s_cat_raw(p, "favfilm="); for (int i = 0; i < FILM_FAV_BYTES; i++) { *p++ = H[film_fav[i] >> 4]; *p++ = H[film_fav[i] & 15]; } *p++ = '\n'; *p = 0;
      if (n_lut_fav > 0 && p < buf + NOVA_SCRATCH - 700) { p = s_cat_raw(p, "favlut=");
          for (int i = 0; i < n_lut_fav && p < buf + NOVA_SCRATCH - 300; i++) { if (i) *p++ = '|'; for (const char *q = lut_fav[i]; *q; q++) *p++ = *q; }
          *p++ = '\n'; *p = 0; } }
    if (n_rec > 0) { p = s_cat_raw(p, "recent="); for (int i = 0; i < n_rec; i++) { if (i) *p++ = ','; p += fmt_int(p, rec_film[i]); } *p++ = '\n'; *p = 0; }
    for (int i = 0; i < n_base && p < buf + NOVA_SCRATCH - 600; i++) { p = s_cat_raw(p, "lutbase."); p = s_cat_raw(p, base_name[i]); *p++ = '='; *p++ = (char)('0' + base_val[i]); *p++ = '\n'; *p = 0; }   /* card LUT bases */
    if (comp_off) p = put_kv(p, "lutcomp", 0);
    p = s9_cfg_save(p);                                                  /* S9: options + My Menu (< 256 bytes) */
    p = s_cat_raw(p, "end\n");
    cfg.lut = lut_saved;                                                /* b28 */
    return (int)(p - buf);
}
static int file_hash(const char *path, u32 *h, int *len)                /* streamed: no second buffer */
{
    char b[128]; if (p_fopen(path)) return -1; u32 x = 0x811c9dc5u; int n = 0, k;
    while ((k = p_fread(b, sizeof b)) > 0) { for (int i = 0; i < k; i++) x = (x ^ (u8)b[i]) * 0x01000193u; n += k; if (k < (int)sizeof b) break; }
    p_fclose(); *h = x; *len = n; return 0;
}
static int write_verified(const char *path, const char *buf, int n)
{
    if (p_file_write_all(path, buf, (u32)n) != n) return -1;                 /* b29b: fs_write comes back short */

    u32 h; int len; return file_hash(path, &h, &len) == 0 && len == n && h == fnv(buf, n) ? 0 : -2;
}
volatile u32 cfg_stats[6];                                              /* writes, write failures, skipped (equal), deferred (unsafe), loads ok, loads rejected */
static u32 as_seen, as_written, as_change_t, as_check_t, as_key_t; static int as_init, as_force;
static int cfg_write_now(void)
{
    char *buf = nova_scratch; int n = cfg_serialize(buf); u32 h = fnv(buf, n);
    int r = write_verified(NEW_PATH, buf, n);                            /* 1. the new text next to the old file */
    if (r == 0) r = write_verified(CFG_PATH, buf, n);                    /* 2. the file itself */
    if (r == 0) { p_file_remove(NEW_PATH); as_written = h; cfg_stats[0]++; return 0; }   /* 3. */
    cfg_stats[1]++; return r;
}
static u32 as_any_t;
static int cfg_write_safe_now(int open)                                 /* the conditions of the comment above */
{
    /* b23 (F.43): the owner switched settings on and powered off with NOVA's menu still open -> nothing was saved
     * (e.g. "Remove 29:59 limit" off again after the restart). Now also written while the menu is open once no key
     * has been pressed for 4 s, and at once when the menu closes. */
    if (open) return 0;                          /* b26: no card writes while a NOVA menu is open (menus froze on the camera, b25); saved at once when it closes */
    if (s9_native_active() || p_recording() || p_peek32(0x01d6dbd4) != 1) return 0;
    if (as_key_t && p_ticks() - as_key_t < 4000) return 0;
    return 1;
}
void feat_autosave_tick(u32 now, int open)
{
    if (nova_raw_keys() & 0x03) as_key_t = now ? now : 1;               /* half / full press: the camera may write a file now */
    { static int was_open; if (nova_raw_keys() || (open && !was_open)) as_any_t = now ? now : 1;
      if (was_open && !open) { as_force = 1; as_change_t = 0; } was_open = open; }   /* b23: menu closed -> save now if anything changed */
    if (!nova_running()) return;
    u32 interval = (!as_init || open || as_force || as_seen != as_written || (as_any_t && (u32)(now - as_any_t) < 6000u)) ? 500u : 5000u;
    if (now - as_check_t < interval) return;
    as_check_t = now;
    int n = cfg_serialize(nova_scratch); u32 h = fnv(nova_scratch, n);
    if (!as_init) { as_init = 1; as_seen = as_written = h; return; }      /* the state right after start-up counts as saved */
    if (h != as_seen) { as_seen = h; as_change_t = now; }
    if (h == as_written) { as_force = 0; return; }
    if (!as_force && now - as_change_t < 2000) return;                   /* debounce: 2 s after the last change */
    if (!cfg_write_safe_now(open)) { cfg_stats[3]++; return; }
    as_force = 0; cfg_write_now();
}
/* b21 (F.43): camera settings (NOVACSnn.BIN, G9 port 4) saved automatically and reloaded at NOVA start, switch
 * "Auto save + reload" (default on). Reload: at start-up, only when the file is valid and differs from the camera's current
 * settings (firmware apply chain in the UI task, g9cs_restore). Save: when the settings differ from the file for 10 s,
 * at most once a minute, with the NOVA.CFG rules (no menu, no recording, shooting screen, 4 s after a shutter press) and
 * the file gate (nova_fs_ok). Never in the first 20 s after NOVA came up (a reload may still be running). */
int g9cs_init(void); int g9cs_payload_crc(int with_slots, u32 *crc); int g9cs_current_crc(int with_slots, u32 *crc); u32 g9cs_file_crc(int slot); int g9cs_save(int slot, int with_slots); int g9cs_restore(int slot, int with_slots);
volatile int cs_auto_dbg[4];                                            /* reloads, saves, last result, last crc */
static u32 cs_file, cs_t0, cs_diff_t, cs_save_t; static int cs_ok = -1;
void feat_cs_boot(void)
{
    cs_t0 = p_ticks(); if (!cs_t0) cs_t0 = 1; cs_ok = g9cs_init();
    if (cs_ok || !cfg.g9_cs_auto) return;
    u32 cur = 0; cs_file = g9cs_file_crc(cfg.g9_cs_slot);
    if (cs_file && !g9cs_payload_crc(cfg.g9_cs_cslots, &cur) && cur != cs_file) { cs_auto_dbg[2] = g9cs_restore(cfg.g9_cs_slot, cfg.g9_cs_cslots); cs_auto_dbg[0]++; }
}
static void cs_auto_tick(u32 now, int open)
{
    extern int nova_fs_ok(void); static u32 last;
    if (!cfg.g9_cs_auto || cs_ok != 0 || !cs_t0 || now - cs_t0 < 20000u || now - last < 2500u) return;
    last = now;
    u32 cur = 0; if (g9cs_payload_crc(cfg.g9_cs_cslots, &cur)) return;
    cs_auto_dbg[3] = (int)cur;
    if (cur == cs_file) { cs_diff_t = 0; return; }
    if (!cs_diff_t) { cs_diff_t = now; return; }
    if (now - cs_diff_t < 10000u || (cs_save_t && now - cs_save_t < 60000u)) return;
    if (!cfg_write_safe_now(open) || !nova_fs_ok()) return;
    int r = g9cs_save(cfg.g9_cs_slot, cfg.g9_cs_cslots); cs_auto_dbg[2] = r; cs_save_t = now ? now : 1;
    if (r > 0) { cs_file = cur; cs_diff_t = 0; cs_auto_dbg[1]++; }
}
void feat_save(void)                                                    /* "Save now": at the next safe moment, no debounce */
{
    as_force = 1; as_change_t = 0;
    menu_toast(tr("Settings will be saved when the menu closes"), 1500);
}
void feat_recent_touch(void) { as_force = 1; as_change_t = 0; }          /* the RECENT shelf changed: persist it on the next safe moment */
const char *feat_cfg_state(void)
{
    if (!as_init) return tr("Not loaded yet");
    if (as_seen != as_written) return tr("Saving after the menu closes");
    return cfg_stats[0] ? tr("Saved") : tr("Up to date");
}
static int keyeq(const char *a, const char *b, int n) { for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0; return b[n] == 0; }
static int cfg_valid(const char *buf, int n)                            /* v2: header and the closing "end" line; older files: accepted as they are */
{
    int v2 = n > 18 && buf[0] == '#' && buf[2] == 'N' && buf[3] == 'O' && buf[4] == 'V' && buf[5] == 'A' && buf[16] == 'v' && buf[17] == '2';
    if (!v2) return n > 0 && buf[0] != '#';
    return n >= 4 && buf[n - 4] == 'e' && buf[n - 3] == 'n' && buf[n - 2] == 'd' && buf[n - 1] == '\n' && (n == 4 || buf[n - 5] == '\n');
}
static int hexv(char c) { if (c >= '0' && c <= '9') return c - '0'; if (c >= 'a' && c <= 'f') return c - 'a' + 10; if (c >= 'A' && c <= 'F') return c - 'A' + 10; return 0; }
static void cfg_parse(char *buf)
{
    char lutname[24]; lutname[0] = 0;
    for (char *l = buf; *l;) {
        char *e = l; while (*e && *e != '=' && *e != '\n') e++;
        if (*e == '=' && *l != '#') { int v = 0, neg = 0, digits = 0; char *q = e + 1; if (*q == '-') { neg = 1; q++; } while (*q >= '0' && *q <= '9') { v = v < 100000000 ? v * 10 + (*q - '0') : 1000000000; q++; digits++; } if (neg) v = -v;
            int kl = (int)(e - l), bad = !digits || (*q && *q != '\n' && *q != '\r');
            s9_cfg_line(l, kl, e + 1);                                   /* S9: */
#define X(nm, lo, hi) if (keyeq(l, #nm, kl)) cfg.nm = (bad || v < (lo) || v > (hi)) ? cfg_def.nm : v;
            CFG_ITEMS(X)
            G9P_CFG_ITEMS(X)   /* G9P */
#undef X
#define X(k, var, lo, hi, def) if (keyeq(l, #k, kl)) var = (bad || v < (lo) || v > (hi)) ? (def) : v;
            EXTRA_ITEMS(X)
#undef X
            if (kl == 7 && keyeq(l, "lutcomp", 7) && !bad && v == 0) boot_comp_off = 1;
            if (kl == 9 && keyeq(l, "open_gate", 9) && !bad && v == 2) { cfg.open_gate = 0; cfg.c24 = 4; }
            if (keyeq(l, "lutname", kl)) { int k = 0; for (const char *r = e + 1; *r && *r != '\n' && *r != '\r' && k < 19; r++) lutname[k++] = *r; lutname[k] = 0; }
            if (kl == 8 && keyeq(l, "favfilm0", 8)) { film_fav0 = (unsigned char)(v != 0); }
            if (kl == 7 && keyeq(l, "favfilm", 7)) { for (int i = 0; i < FILM_FAV_BYTES && e[1 + i * 2] > ' ' && e[2 + i * 2] > ' '; i++) film_fav[i] = (unsigned char)((hexv(e[1 + i * 2]) << 4) | hexv(e[2 + i * 2])); }
            if (kl == 6 && keyeq(l, "favlut", 6)) { n_lut_fav = 0; const char *r = e + 1;
                while (*r && *r != '\n' && *r != '\r' && n_lut_fav < MAX_LUT_FAV) { int k = 0; while (*r && *r != '|' && *r != '\n' && *r != '\r' && k < 19) lut_fav[n_lut_fav][k++] = *r++; lut_fav[n_lut_fav][k] = 0; n_lut_fav++; if (*r == '|') r++; } }
            if (kl == 6 && keyeq(l, "recent", 6)) { n_rec = 0; const char *r = e + 1;
                while (*r && *r != '\n' && *r != '\r' && n_rec < MAX_RECENT) { int v = 0, d = 0; while (*r >= '0' && *r <= '9') { v = v * 10 + (*r++ - '0'); d++; } if (d && v >= 1 && v <= look_count()) rec_film[n_rec++] = v; if (*r == ',') r++; else break; } }
            if (kl > 8 && kl < 8 + CUBE_NAME_LEN && l[0] == 'l' && l[1] == 'u' && l[2] == 't' && l[3] == 'b' && l[4] == 'a' && l[5] == 's' && l[6] == 'e' && l[7] == '.') {
                char nm[CUBE_NAME_LEN]; int k = 0; for (const char *r = l + 8; r < e; r++) nm[k++] = *r; nm[k] = 0; base_store(nm, v); }
        }
        while (*l && *l != '\n') l++; if (*l) l++;
    }
    if (cfg.look > look_count()) cfg.look = 0;
    if (cfg.lut > 0 && lutname[0]) {                                     /* same LUT as before, wherever it is in today's list */
        if (cfg.lut > n_luts || !name19(lut_name[cfg.lut - 1], lutname)) { int f = 0; for (int i = 0; i < n_luts && !f; i++) if (name19(lut_name[i], lutname)) f = i + 1; cfg.lut = f; }
    }
    if (cfg.lut > n_luts) cfg.lut = 0;
}
int cfg_load_result;                                                     /* 1 NOVA.CFG, 2 NOVA.NEW, 0 no file, -1 damaged (defaults) */
void feat_load(void)
{
    char *buf = nova_scratch; cfg_load_result = 0;
    for (int k = 0; k < 2; k++) {
        int n = p_file_read(k ? NEW_PATH : CFG_PATH, buf, NOVA_SCRATCH - 1);
        if (n <= 0) continue;
        if (n >= NOVA_SCRATCH - 1 || !cfg_valid(buf, n)) { cfg_load_result = -1; cfg_stats[5]++; continue; }
        buf[n] = 0; cfg_parse(buf); cfg_load_result = k + 1; cfg_stats[4]++; return;
    }
}
/* "Reset NOVA settings": everything back to the defaults and switched off, the file removed (the next change writes a new one) */
void feat_reset_all(void)
{
    p_file_remove(CFG_PATH); p_file_remove(NEW_PATH);
    feat_defaults(); s9_cfg_defaults();
    feat_apply_look(); feat_apply_rec_limit(); feat_apply_video(); feat_apply_sscan(); feat_apply_ecm(); feat_apply_livend(); feat_apply_assist(); feat_apply_native(); feat_apply_camui();
    feat_grain_changed(); og_uv_changed(); snap_remove();
    as_seen = as_written = fnv(nova_scratch, cfg_serialize(nova_scratch)); as_force = 0;
    set_status("NOVA settings reset; NOVA.CFG removed");
}
/* Start-up: settings from NOVA.CFG are applied ONCE, in NOVA's task, after the camera is ready (fw.c), never in a start the
 * crash-loop breaker skipped. Through the same functions (and the same precondition checks) as a change in the menu:
 *   applied:  looks / films / Real Time LUT / instant mode / texture (image-engine hook), tone tuner, colour mixer,
 *             L.Monochrome D, 29:59 limit, overlays and interface options, S9 menu options and My Menu, Cinelike D / V in
 *             Photo Style, ALC off, EC in M, camera menu theme, G9 ports only if "Apply at start-up" is on (as before);
 *   video modes (open gate, 4K 24p, hidden quality, 4K bitrate, Synchro Scan, Ultraviolet): applied only if their own
 *             preconditions hold at that moment (Rec Format MP4, Rec Quality, Aspect Ratio, not recording, 4K Photo off,
 *             Creative Video mode for Synchro Scan); otherwise left off and a note says which ones;
 *   not applied: stills grain (its hooks still go in only after a film load or a Grain change by hand: the forced Rough
 *             path is untested on the camera); USB webcam (not a setting). */
static char boot_note[80];
const char *feat_boot_note(void) { return boot_note; }
void feat_boot_apply(void)
{
    nova_rtc_ymd = p_rtc_ymd();
    { int comp = feat_vlog_companion(cfg.look);
      if (comp >= 0 && (cfg.lut > 0 || boot_comp_off)) {
          auto_look = cfg.look;
          auto_lut = (cfg.lut == n_pack_luts + comp + 1) ? cfg.lut : -1;
      }
      boot_comp_off = 0; }
    feat_apply_look(); feat_apply_rec_limit();
    if (cfg.touch) p_touch_enable(1);
    if (cfg.cinelike) feat_apply_native();
    if (cfg.alc_off) feat_apply_assist();
    if (cfg.ecm) feat_apply_ecm();
    if (live_nd) livend_set(live_nd, live_nd_auto);
    if (snap_on) snap_apply();
    if (cfg.cam_accent) feat_apply_camui();
    cfg.br4k = 0;                                                      /* 1.0: 4K bitrate (experimental) is never re-applied at start: Camera */
    int w_og = cfg.open_gate, w_c24 = cfg.c24, w_vq = cfg.vq, w_ss = cfg.sscan; boot_note[0] = 0;
    if (!p_recording()) br_apply();                                     /* b20: bitrate tables checked against stock at every start */
    if ((w_og || w_c24 || w_vq || cfg.br4k) && !p_recording()) feat_apply_video();
    else if (w_og || w_c24 || w_vq) cfg.open_gate = cfg.c24 = cfg.vq = 0;
    if (w_ss) feat_apply_sscan();
    { void feat_cs_boot(void); feat_cs_boot(); void feat_vq_boot_check(void); feat_vq_boot_check(); }                        /* b21 (F.43): camera settings reloaded if they differ from the file */
    if (og_uv && (cfg.open_gate || cfg.c24 == 4)) og_uv_changed();
    { char *p = boot_note; int n = 0;
      if (w_og && !cfg.open_gate) { p = s_catn(p, tr("Open gate"), boot_note + sizeof boot_note); n++; }
      if (w_c24 && !cfg.c24) { if (n++) p = s_catn(p, ", ", boot_note + sizeof boot_note); p = s_catn(p, tr("4K 24p"), boot_note + sizeof boot_note); }
      if (w_vq && !cfg.vq) { if (n++) p = s_catn(p, ", ", boot_note + sizeof boot_note); p = s_catn(p, tr("Hidden quality"), boot_note + sizeof boot_note); }
      if (w_ss && !cfg.sscan) { if (n++) p = s_catn(p, ", ", boot_note + sizeof boot_note); p = s_catn(p, tr("Synchro Scan"), boot_note + sizeof boot_note); }
      if (n) { s_catn(p, tr(": not restored (camera not set for it)"), boot_note + sizeof boot_note); feat_note(boot_note, 5000); } }
    if (cfg_load_result < 0) feat_note(tr("NOVA.CFG damaged: defaults used"), 4000);
    if (feat_grain_level() > 0) feat_grain_changed();                   /* stills grain: saved Grain setting / the film's default grain (as in YukinoWD nova-WD 1.0.5) */
}
void feat_init(void) { feat_defaults(); luts_scan(); user_looks_scan(); feat_load(); i18n_init(); ucam_init(); snap_init(); }
/* b26: menu freezes on the camera (b25). Longest time each step of NOVA's loop took, with the menu open / closed, for USB
 * reads: nova_step_max[id] (ms), nova_step_open[id] = same while a menu was open. ids: 0 render (fw.c), 1 NOVA.CFG
 * autosave, 2 camera-settings auto-save, 3 .cube conversion, 4 card LUT rescan, 5 24p fixer, 6 webcam poll (fw.c),
 * 7 whole feat_tick. */
volatile u32 nova_step_max[8], nova_step_open[8];
void step_max(int id, u32 t0) { extern int menu_is_open(void); u32 d = p_ticks() - t0; if (d > nova_step_max[id]) nova_step_max[id] = d; if (menu_is_open() && d > nova_step_open[id]) nova_step_open[id] = d; }
int feat_needs_fast_poll(void)
{
    extern int livend_busy(void);
    extern int snap_busy(void);
    if (led_phase || feat_boot_chip_pending() || look_pending || og_is24() || og_settle_at) return 1;
    if (snap_busy() || livend_busy()) return 1;
    for (int c = 0; c < n_cubes && c < CUBE_CACHE; c++) if (!cube_cache_ok[c]) return 1;
    return 0;
}
void feat_tick(u32 now, int open)
{
    g9p_tick(now, open);   /* G9P */
    livend_poll(now, open);
    snap_poll(now, open);
    { extern void og_dial_changed(int dm); og_dial_changed(0); }
    /* Immediate dial-leave guard for 4:3 Open Gate + follow-up refresh 180 ms after dial transitions
     * so neither 16:9 nor 4:3 latches a stale sensor/display window mid-transition. */
    { static int og_v_last = -1; int og_v = og_video_ok();
      if (!p_recording()) {
          if (og_is24() && !og_v && og_aspect_want() != 0) {
              og_set(0); og_suspended = 1; og_resume_cnt = 0;
              og_refresh(0);
              og_settle_at = (now + 180u) ? (now + 180u) : 1u;
          }
          if (og_v_last >= 0 && og_v != og_v_last && (og_is24() || og_suspended))
              og_settle_at = (now + 180u) ? (now + 180u) : 1u;
          if (og_settle_at && (int)(now - og_settle_at) >= 0) {
              og_settle_at = 0; og_refresh(0);
          }
      } else { og_settle_at = 0; }
      og_v_last = og_v; }
    /* b28: a film loaded or unloaded from the menu is applied HERE, after the menu let go of the screen; running the
     * apply inside the key handler killed the menu and the key hook on the GX85. */
    { extern int menu_compact(void); if (look_pending && (!open || menu_compact())) { look_pending = 0; feat_apply_look(); } }
    { u32 t0 = p_ticks(); feat_autosave_tick(now, open); step_max(1, t0); t0 = p_ticks(); cs_auto_tick(now, open); step_max(2, t0); } vq_trace_tick(now);
    { static u32 key_t; if (nova_raw_keys()) key_t = now ? now : 1;      /* b24: card LUT tables built in the background */
      (void)key_t; if (!open) { u32 t0 = p_ticks(); cube_cache_step(); step_max(3, t0); } }   /* b26: never while a menu is open */
    { static u32 lt; if (nova_running() && now - lt >= 500) { lt = now; int l0 = i18n_lang(); i18n_tick(); if (i18n_lang() != l0) { extern void pages_lang_names(void); pages_lang_names(); } } }   /* phase 4: Auto follows the camera */
    { static u32 rt; if (still_date && now - rt >= 30000u) { rt = now; nova_rtc_ymd = p_rtc_ymd(); } }
    static u32 slow; if (now - slow >= 150) { slow = now; c24_poll();
        if (!c24_state_get() && cfg.c24 && cfg.c24 != 4) {             /* [video-fix] say why it was undone */
            int why = c24_reason_get(); cfg.c24 = 0;
            set_status(why == 1 ? "4K 24p off: Rec Quality was changed" : why == 2 ? "4K 24p off: the camera did not keep Rec Quality 4K 24p (qid 0x28)"
                     : why == 3 ? "4K 24p off: the camera UI did not run the quality change (close the menu and retry)" : "4K 24p off");
            menu_toast(feat_status(), 2500);
        }
        /* Keep user intent across mode-dial sweeps: temporarily remove Open Gate patches while preconditions
         * don't match (dial away from Video / 4K Photo / non-4K24p / non-4:3) and auto-resume once ready again. */
        if (!p_recording()) {
            og_mode_sync();
            /* b29: in a stills mode the Rec Format / Rec Quality values are only archived settings, so they still read
             * MP4 / 4K 24p and the 4128-wide readout kept cropping the still preview - the dial has to be part of it. */
            /* v11: the 16:9 kind (og_aspect_want() == 0) writes its own window/request and keeps the camera's capture
             * key, so it does not depend on the dial: Open Gate now stays up across a stills dial sweep instead of
             * being torn down and re-applied two ticks later. The display tramp and the rec-aspect hook stay dial-gated
             * in opengate.c, so the stills preview, the photographs and the LV frame are untouched. */
            int pre_ok = (og_video_ok() || !og_aspect_want()) && !c24_state_get() && p_peek8(S_BASE + 0x15c) == 5 && !og_drive_4kphoto()
                && (!og_aspect_want() || (p_peek16(0x01f5d0c8u + 0x34e) & 0xf00u) == og_aspect_want()) && p_peek8(S_BASE + 0x1db) == 0x28u;
            int og_cfg = cfg.open_gate || cfg.c24 == 4;
            if (!og_cfg) {
                if (og_is24()) { og_set(0); if (og_video_ok()) og_refresh(0); }
                og_suspended = 0; og_resume_cnt = 0;
            } else if (og_is24() && !pre_ok) {
                og_set(0); og_suspended = 1; og_resume_cnt = 0; og_refresh(0);
                if (og_video_ok()) { set_status(og_aspect_want() == 0x300u ? "Open gate paused (needs MP4 4K 24p & 16:9)" : "Open gate paused (needs MP4 4K 24p & 4:3)"); menu_toast(feat_status(), 2000); }
            } else if (!og_is24() && og_suspended) {
                if (og_video_ok() && pre_ok) {
                    if (++og_resume_cnt >= 2) {
                        og_resume_cnt = 0;
                        if (og_set(1) == 0) { og_suspended = 0; og_refresh(1); set_status(og_is169() ? "4K 24p 16:9 full width active" : "Open gate 4:3 active"); menu_toast(feat_status(), 2000); }
                    }
                } else og_resume_cnt = 0;
            } else if (c24_state_get()) { og_suspended = 0; cfg.open_gate = 0; }
        }
        { extern volatile u32 nova_card_events; extern int nova_fs_ok(void); static u32 ce_seen;   /* b20 (D.24): card back in: rescan its LUTs */
          extern void pages_luts_changed(void); static int was_open;
          if (nova_card_events != ce_seen && !open && nova_fs_ok() && p_peek8(0x01d78682u)) { u32 t0 = p_ticks(); ce_seen = nova_card_events; luts_rescan_card(); pages_luts_changed(); step_max(4, t0); }
          /* b26: no rescan when the menu opens any more (16 opens + a directory listing on the menu's task); the card part is
           * rescanned when the card comes back (menu closed) */
          was_open = open; }
        { static int br_rec_was; static u32 br_rec_t0;          /* b20: a bitrate override whose recording dies within 3 s is undone */
          int rec = p_recording();
          if (rec && !br_rec_was) br_rec_t0 = now;
          if (!rec && br_rec_was && cfg.br4k && now - br_rec_t0 < 3000u) { cfg.br4k = 0; br_apply(); feat_note(tr("4K bitrate: the recording failed, back to Camera"), 6000); }
          br_rec_was = rec; }
        { u32 tf = p_ticks(); int fx = c24_fix_poll(); step_max(5, tf);                      /* [video-fix 7] make our 24.00p file playable in camera */
          if (fx) { extern char c24_fix_path[], c24_fixed[]; const char *pp = fx > 0 ? c24_fixed : c24_fix_path; static char m[80]; m[0] = 0;
                    char *q = s_cat(m, fx > 0 ? "24.00p file marked playable: " : "24.00p playback mark FAILED: ");
                    s_catn(q, pp + (pp[0] ? 8 : 0), m + sizeof m); set_status(m); menu_toast(feat_status(), 4000); } }
        sscan_poll(); ecm_poll(); }
}
