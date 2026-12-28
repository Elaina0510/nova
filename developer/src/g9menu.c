/* g9menu.c -- G9P (build 3, part C): menu glue for the G9 feature ports (g9_*.c, map/g9-ports.md §0.1).
 * Settings: cfg.g9_* (feat.h, NOVA.CFG keys g9_*).  Rows: g9menu.h G9P_*_ITEMS (spliced into pages.c) + the sub-pages here.
 * Contexts: menu handlers and g9p_tick run in NOVA's task; g9p_fn_code runs in the camera's UI task (Fn hook) and only
 * calls the g9 Fn dispatcher (non-blocking) or flags work for NOVA's task (rating = file I/O with a 64 KiB work buffer). */
#include "g9menu.h"
#include "feat.h"
#include "g9ports.h"
#define N(a) (int)(sizeof(a) / sizeof(a[0]))

#ifdef __arm__
int fn_extra_set(int (*h)(int code));                /* native.c (G9P) */
#else   /* ---- PC simulator: module stubs (the modules themselves are tested on the camera image by emu.py) ---- */
static int fn_extra_set(int (*h)(int)) { (void)h; return 0; }
int  g9_ae_init(void) { return 0; } int g9_ae_apply(const g9_ae_cfg *c) { (void)c; return 0; } void g9_ae_remove(void) {}
int  g9_night_init(void) { return 0; } int g9_night_apply(const g9_night_cfg *c) { (void)c; return 0; } void g9_night_remove(void) {} void g9_night_poll(void) {}
int  g9_night_active(void) { return 0; }
int  g9_afscope_init(void) { return 0; } int g9_afscope_apply(const g9_afscope_cfg *c) { (void)c; return 0; } void g9_afscope_remove(void) {}
int  g9_fnx_init(void) { return 0; } int g9_fnx_apply(const g9_fnx_cfg *c) { (void)c; return 0; } void g9_fnx_remove(void) {} int g9_fnx_oplock(void) { return 0; }
int  g9_fn_run(int id, int p) { (void)id; (void)p; return 1; } void g9_fn_set_hold_id(int id) { (void)id; } volatile u32 g9_fn_hold_mask;
int  g9cs_init(void) { return 0; } int g9cs_save(int s, int w) { (void)s; (void)w; return 762; } int g9cs_check(int s) { (void)s; return 0; }
int  g9cs_delete(int s) { (void)s; return 0; }
void nova_request_open(void) {}
#endif

/* ------------------------------------------------------------------ value lists */
const char *const G9P_MINSS[G9P_N_MINSS] = {"AUTO", "1/16000", "1/13000", "1/10000", "1/8000", "1/6400", "1/5000", "1/4000", "1/3200", "1/2500",
    "1/2000", "1/1600", "1/1300", "1/1000", "1/800", "1/640", "1/500", "1/400", "1/320", "1/250", "1/200", "1/160", "1/125", "1/100", "1/80",
    "1/60", "1/50", "1/40", "1/30", "1/25", "1/20", "1/15", "1/13", "1/10", "1/8", "1/6", "1/5", "1/4", "1/3.2", "1/2.5", "1/2", "1/1.6", "1/1.3", "1\""};
const char *const G9P_ISOLO[G9P_N_ISOLO] = {"AUTO (200)", "100", "125", "160", "200", "250", "320", "400", "500", "640", "800", "1000", "1250", "1600", "2000", "2500", "3200"};
static const u16 ISOLO_V[G9P_N_ISOLO] = {0, 100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000, 2500, 3200};
const char *const G9P_ISOHI[G9P_N_ISOHI] = {"AUTO (3200)", "200", "250", "320", "400", "500", "640", "800", "1000", "1250", "1600", "2000", "2500", "3200",
    "4000", "5000", "6400", "8000", "10000", "12800", "16000", "20000", "25600"};
static const u16 ISOHI_V[G9P_N_ISOHI] = {0, 200, 250, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6400, 8000, 10000, 12800, 16000, 20000, 25600};

static const char *const FN_BTN[] = {"Off", "Fn1", "Fn2", "Fn3", "Fn4", "Touch Fn5", "Touch Fn6", "Touch Fn7", "Touch Fn8", "Touch Fn9"};
static const char *const FN_FUNC[] = {"None", "AF point scope", "Night mode",
    "WB: AWB", "WB: Daylight", "WB: Cloudy", "WB: Shade", "WB: Incandescent", "WB: Flash", "WB: White set 1", "WB: White set 2", "WB: White set 3", "WB: White set 4", "WB: Colour temp.",
    "Style: Standard", "Style: Vivid", "Style: Natural", "Style: Monochrome", "Style: L.Monochrome", "Style: Scenery", "Style: Portrait", "Style: Custom", "Style: Cinelike D", "Style: Cinelike V",
    "Video record", "Rec / playback switch", "Operation lock",
    "Open NOVA", "Snap focus toggle", "Snap focus next"};
#define FN_N N(FN_FUNC)
int g9p_fn_id(int i)
{
    if (i <= 0 || i >= FN_N) return 0;
    if (i <= 2) return i;                                   /* G9FN_AF_SCOPE, G9FN_NIGHT_MODE */
    if (i <= 13) return G9FN_WB_AWB + (i - 3);
    if (i <= 23) return G9FN_PS_STANDARD + (i - 14);
    if (i <= 26) return G9FN_VIDEO_REC + (i - 24);
    if (i == 27) return G9P_FN_OPEN_NOVA;                   /* 27: handled here, not by g9_fn_run */
    if (i == 28) return G9FN_SNAP_TOGGLE;
    return G9FN_SNAP_NEXT;
}

/* ------------------------------------------------------------------ state */
static int ae_init = 1, night_init = 1, fn_init = 1;        /* 1 = not tried yet, 0 ok, <0 refused */
static int ae_on, night_on, fn_on_any, booted;
char g9p_status_text[64];   /* last G9 action result (read by emu.py) */
#define status g9p_status_text
static void st(const char *a, const char *b) { status[0] = 0; s_cat(status, a); if (b) s_cat(status, b); }
const char *g9p_status(void) { return status; }
static const char *err_text(int r)
{
    switch (r) {
    case G9P_ERR_VERSION: return "firmware bytes differ (v1.2 only)";
    case G9P_ERR_STATE: return "not possible now";
    case G9P_ERR_ARG: return "invalid combination";
    case G9P_ERR_IO: return "card error";
    case G9CS_E_MAGIC: return "no valid file";
    case G9CS_E_MODEL: return "file from another camera / firmware";
    case G9CS_E_LEN: return "file length wrong";
    case G9CS_E_CRC: return "file damaged (CRC)";
    case G9CS_E_RANGE: return "a value out of range";
    case G9CS_E_CUSTOM: return "leave the C mode first";
    case G9CS_E_SIG: return "check failed, rolled back";
    default: return "refused";
    }
}
static int once(int *st_, int (*fn)(void)) { if (*st_ == 1) *st_ = fn(); return *st_; }

/* ------------------------------------------------------------------ 1+2: Auto ISO / min shutter / exposure offset */
static int ae_apply(void)
{
    g9_ae_cfg c; p_memset(&c, 0, sizeof c);
    c.minss_photo = (u8)cfg.g9_minss; c.minss_flash = (u8)cfg.g9_minss_flash;
    c.iso_lo_photo = ISOLO_V[cfg.g9_isolo]; c.iso_hi_photo = ISOHI_V[cfg.g9_isohi]; c.iso_hi_video = ISOHI_V[cfg.g9_isohiv];
    c.expo_ofs[0] = (signed char)cfg.g9_eo_multi; c.expo_ofs[1] = (signed char)cfg.g9_eo_centre; c.expo_ofs[2] = (signed char)cfg.g9_eo_spot;
    int any = c.minss_photo || c.iso_lo_photo || c.iso_hi_photo || c.iso_hi_video || c.expo_ofs[0] || c.expo_ofs[1] || c.expo_ofs[2];
    if (!any) { if (ae_on) g9_ae_remove(); ae_on = 0; st("Auto ISO: camera defaults (all bytes restored)", 0); return 0; }
    int r = once(&ae_init, g9_ae_init);
    if (r == 0) r = g9_ae_apply(&c);
    if (r < 0) { if (ae_on) g9_ae_remove(); ae_on = 0; st("Auto ISO: ", err_text(r)); return r; }
    ae_on = 1; st("Auto ISO limits set (camera ISO Limit Set must be OFF)", 0); return 0;
}
void g9p_ae_changed(const item *it) { (void)it; ae_apply(); menu_toast(status, 1800); }

/* ------------------------------------------------------------------ 3: night mode */
static int night_apply(void)
{
    g9_night_cfg c = { (u8)!!cfg.g9_night_lcd, (u8)cfg.g9_night_lcdlv, (u8)!!cfg.g9_night_evf, (u8)cfg.g9_night_evflv, (u8)!!cfg.g9_night_luma };
    if (!c.lcd_on && !c.evf_on) { if (night_on) g9_night_remove(); night_on = 0; st("Night mode off", 0); return 0; }
    int r = once(&night_init, g9_night_init);
    if (r == 0) r = g9_night_apply(&c);
    if (r < 0) { night_on = 0; st("Night mode: ", err_text(r)); return r; }
    night_on = 1; st(c.lcd_on && c.evf_on ? "Night mode: monitor + LVF" : c.lcd_on ? "Night mode: monitor" : "Night mode: LVF", 0); return 0;
}
void g9p_night_changed(const item *it) { (void)it; night_apply(); menu_toast(status, 1600); }
const char *g9p_inf_night(const item *it) { (void)it; return (cfg.g9_night_lcd || cfg.g9_night_evf) ? (night_on || g9_night_active() ? "On" : "Set") : "Off"; }

/* ------------------------------------------------------------------ 5+6+7: NOVA Fn (assignment A / B) */
#define FN_MIRROR 0x01f6028fu                                /* Fn table working copy (0x1f600c8+0x1c7), REC slots 0..12 */
static const u8 FN_CODE[2] = { G9P_FN_CODE_A, G9P_FN_CODE_B };
static int fn_slot[2] = { -1, -1 }; static u8 fn_saved[2];
static volatile int fn_last_id, fn_last_r; static volatile u32 fn_seq; static u32 fn_seq_seen;
static int *const FN_BTN_V[2] = { &cfg.g9_fna_btn, &cfg.g9_fnb_btn };
static int *const FN_FN_V[2] = { &cfg.g9_fna_fn, &cfg.g9_fnb_fn };

static void slot_release(int k)
{
    if (fn_slot[k] < 0) return;
    if (p_peek8(FN_MIRROR + (u32)fn_slot[k]) == FN_CODE[k]) p_poke8(FN_MIRROR + (u32)fn_slot[k], fn_saved[k]);
    fn_slot[k] = -1;
}
static int slot_take(int k, int slot)
{
    if (fn_slot[k] == slot) return 0;
    slot_release(k);
    if (slot < 0) return 0;
    if (slot > 8 || slot == fn_slot[k ^ 1]) return G9P_ERR_ARG;                                /* the other assignment */
    u8 m = p_peek8(FN_MIRROR + (u32)slot);
    if (m > 0x67 || (m >= 0x62 && m <= 0x64)) return G9P_ERR_STATE;                            /* not a plain camera function code */
    fn_saved[k] = m; fn_slot[k] = slot;
    p_poke8(FN_MIRROR + (u32)slot, FN_CODE[k]);              /* RAM working copy only: the saved settings (U 0x400df..) stay untouched */
    return 0;
}
int g9p_fn_code(int code)                                    /* UI task */
{
    int k = code == G9P_FN_CODE_A ? 0 : code == G9P_FN_CODE_B ? 1 : -1;
    if (k < 0 || fn_slot[k] < 0) return 0;
    int id = g9p_fn_id(*FN_FN_V[k]), r;
    if (!id) return 1;
    if (id == G9P_FN_OPEN_NOVA) { nova_request_open(); r = 1; }                                    /* only flags NOVA's task (UI task context) */
    else r = g9_fn_run(id, 1);
    fn_last_id = id; fn_last_r = r; fn_seq++;
    return 1;
}
static int fn_apply(void)
{
    int need = 0, r = 0;
    for (int k = 0; k < 2; k++) if (*FN_FN_V[k] && *FN_BTN_V[k]) need = 1;
    if (need) {
        if (once(&fn_init, g9_fnx_init) < 0) { st("NOVA Fn: ", err_text(fn_init)); return fn_init; }
        g9_afscope_init();
        g9_fnx_cfg x = { 1, (u8)!!cfg.g9_lock_cursor, (u8)!!cfg.g9_lock_dial, (u8)!!cfg.g9_lock_disp, (u8)!!cfg.g9_rec_wb };
        g9_afscope_cfg a = { 1, (u8)cfg.g9_af_mag, (u8)!!cfg.g9_af_hold, (u8)cfg.g9_af_disp, (u8)!!cfg.g9_af_force };
        g9_fnx_apply(&x); g9_afscope_apply(&a);
    }
    u32 hold = 0;
    for (int k = 0; k < 2; k++) {
        int want = (*FN_FN_V[k] && *FN_BTN_V[k]) ? *FN_BTN_V[k] - 1 : -1;
        int e = slot_take(k, want);
        if (e < 0) { slot_release(k); r = e; }                  /* kept in cfg (so stepping on works); shown as not applied */
        else if (fn_slot[k] >= 0 && g9p_fn_id(*FN_FN_V[k]) == G9FN_AF_SCOPE && cfg.g9_af_hold)
            hold = fn_slot[k] == 0 ? K_FN1 : fn_slot[k] == 1 ? K_FN2 : 0;                         /* release seen by the key filter (Fn1/Fn2 only) */
    }
    g9_fn_set_hold_id(G9FN_AF_SCOPE); g9_fn_hold_mask = hold;
    fn_on_any = fn_slot[0] >= 0 || fn_slot[1] >= 0;
    if (fn_extra_set(fn_on_any ? g9p_fn_code : 0) < 0) { slot_release(0); slot_release(1); fn_on_any = 0; st("NOVA Fn: Fn hook site differs", 0); return -1; }
    if (!fn_on_any) { g9_fnx_remove(); g9_afscope_remove(); }
    if (r == G9P_ERR_ARG) st("NOVA Fn: that button is already used by NOVA", 0);
    else if (r < 0) st("NOVA Fn: that button holds no camera function", 0);
    else st(fn_on_any ? "NOVA Fn active (until power-off; camera Fn settings unchanged)" : "NOVA Fn: no button assigned", 0);
    return r;
}
static void fn_changed(const item *it) { (void)it; fn_apply(); if (fn_on_any) cfg.g9_boot = 1; menu_toast(status, 1800); }
const char *g9p_inf_fn(const item *it)
{
    (void)it; static char b[40]; b[0] = 0;
    for (int k = 0; k < 2; k++) if (fn_slot[k] >= 0) { if (b[0]) s_cat(b, ", "); s_cat(b, FN_BTN[fn_slot[k] + 1]); }
    if (!b[0]) return (*FN_BTN_V[0] && *FN_FN_V[0]) || (*FN_BTN_V[1] && *FN_FN_V[1]) ? "Not applied" : "Off";
    return b;
}
static const char *inf_fnstate(const item *it)
{
    (void)it; static char b[48]; b[0] = 0;
    if (!fn_on_any) return (*FN_BTN_V[0] && *FN_FN_V[0]) || (*FN_BTN_V[1] && *FN_FN_V[1]) ? "Saved, not applied: change a row" : "No button assigned";
    s_cat(b, "Active"); if (g9_fnx_oplock()) s_cat(b, ", operation lock ON"); return b;
}
static void fn_panel(const page *p, int sel, int x, int y, int w, int h)
{
    (void)p; (void)sel; (void)w; (void)h;
    g_text(&F_BOLD, x + 16, y + 12, "Button map", T.text);
    for (int k = 0; k < 2; k++) {
        int yy = y + 50 + k * 64; const char *btn = *FN_BTN_V[k] ? FN_BTN[*FN_BTN_V[k]] : "no button";
        g_rrect(x + 14, yy, 96, 28, 8, fn_slot[k] >= 0 ? T.accent : RGB(20,20,24));
        g_text_c(&F_SMALL, x + 62, yy + 5, btn, fn_slot[k] >= 0 ? T.accent_text : T.dim);
        g_text(&F_SMALL, x + 120, yy + 5, FN_FUNC[*FN_FN_V[k] < FN_N ? *FN_FN_V[k] : 0], T.text);
        g_text(&F_SMALL, x + 120, yy + 27, k ? "NOVA Fn B" : "NOVA Fn A", T.dim);
    }
    g_text(&F_SMALL, x + 16, y + 190, "Camera Fn settings stay as", T.dim);
    g_text(&F_SMALL, x + 16, y + 209, "they are; the button is back", T.dim);
    g_text(&F_SMALL, x + 16, y + 228, "at power-off or when Off.", T.dim);
}

/* ------------------------------------------------------------------ sub-pages */
static const item it_eo[] = {
 {"Multi metering", IT_INT, FL_EXP, IC_EXPOSURE, &cfg.g9_eo_multi, 0,0, -6,6,1,"/6 EV", g9p_ae_changed, 0, "Added to the metered exposure in multi metering (+ = brighter); exposure compensation still adds on top", 0},
 {"Centre weighted", IT_INT, FL_EXP, IC_EXPOSURE, &cfg.g9_eo_centre, 0,0, -6,6,1,"/6 EV", g9p_ae_changed, 0, "Offset for centre-weighted metering", 0},
 {"Spot", IT_INT, FL_EXP, IC_EXPOSURE, &cfg.g9_eo_spot, 0,0, -6,6,1,"/6 EV", g9p_ae_changed, 0, "Offset for spot metering", 0},
};
const page g9p_pg_eo = {"Exposure offset adjust", IC_EXPOSURE, it_eo, N(it_eo), 0, "Per metering mode, like newer Lumix cameras"};
static const item it_night[] = {
 {"Monitor in red", IT_TOGGLE, FL_EXP, IC_MONITOR, &cfg.g9_night_lcd, 0,0, 0,0,0,0, g9p_night_changed, 0, "Rear monitor: live view and camera info shown in red", 0},
 {"Monitor level", IT_INT, 0, IC_BRIGHTNESS_6, &cfg.g9_night_lcdlv, 0,0, 1,5,1,0, g9p_night_changed, 0, "Red brightness 1 (dim) .. 5 (full)", 0},
 {"LVF in red", IT_TOGGLE, FL_EXP, IC_VISIBILITY, &cfg.g9_night_evf, 0,0, 0,0,0,0, g9p_night_changed, 0, "Viewfinder in red (switches with the eye sensor by itself)", 0},
 {"LVF level", IT_INT, 0, IC_BRIGHTNESS_6, &cfg.g9_night_evflv, 0,0, 1,5,1,0, g9p_night_changed, 0, "Red brightness 1 (dim) .. 5 (full)", 0},
 {"Brightness to red", IT_TOGGLE, FL_EXP, IC_MONOCHROME_PHOTOS, &cfg.g9_night_luma, 0,0, 0,0,0,0, g9p_night_changed, 0, "On: the whole picture as red brightness (blue and green stay visible). Off: red channel only", 0},
};
const page g9p_pg_night = {"Night mode", IC_BRIGHTNESS_6, it_night, N(it_night), 0, "Also as an Fn function (NOVA Fn)"};
static const char *const AFMAG[] = {"Camera (MF assist)", "3x", "6x", "10x"};
static const char *const AFHOLD[] = {"Toggle", "Hold (Fn1 / Fn2)"};
static const char *const AFDISP[] = {"Camera setting", "Full", "PIP"};
static const item it_af[] = {
 {"Magnification", IT_CHOICE, 0, IC_FILTER_CENTER_FOCUS, &cfg.g9_af_mag, AFMAG, N(AFMAG), 0,0,0,0, fn_changed, 0, "Enlargement while the scope is open; the camera's MF-assist value comes back when it closes", 0},
 {"Button behaviour", IT_CHOICE, 0, IC_TOUCH_APP, &cfg.g9_af_hold, AFHOLD, N(AFHOLD), 0,0,0,0, fn_changed, 0, "Toggle: press opens, next press closes. Hold: open while held (only on Fn1 / Fn2)", 0},
 {"Display", IT_CHOICE, 0, IC_ASPECT_RATIO, &cfg.g9_af_disp, AFDISP, N(AFDISP), 0,0,0,0, fn_changed, 0, "Full screen or picture-in-picture", 0},
 {"Also in AFS without AF lock", IT_TOGGLE, FL_EXP, IC_SCIENCE, &cfg.g9_af_force, 0,0, 0,0,0,0, fn_changed, 0, "Untested: opens the scope in AFS without half-press. Leave off for the first tests", 0},
};
const page g9p_pg_afscope = {"AF point scope", IC_FILTER_CENTER_FOCUS, it_af, N(it_af), 0, "Works in MF, or AFS with AF+MF on while AF is locked"};
static const item it_fn[] = {
 {"NOVA Fn A: button", IT_CHOICE, FL_EXP, IC_TOUCH_APP, &cfg.g9_fna_btn, FN_BTN, N(FN_BTN), 0,0,0,0, fn_changed, 0, "Camera Fn button that runs function A (not the one that opens NOVA)", 0},
 {"NOVA Fn A: function", IT_CHOICE, FL_EXP, IC_APPS, &cfg.g9_fna_fn, FN_FUNC, FN_N, 0,0,0,0, fn_changed, 0, "What that button does. Open NOVA = the NOVA menu (S9 style: its NOVA tab)", 0},
 {"NOVA Fn B: button", IT_CHOICE, FL_EXP, IC_TOUCH_APP, &cfg.g9_fnb_btn, FN_BTN, N(FN_BTN), 0,0,0,0, fn_changed, 0, "A second button with its own function", 0},
 {"NOVA Fn B: function", IT_CHOICE, FL_EXP, IC_APPS, &cfg.g9_fnb_fn, FN_FUNC, FN_N, 0,0,0,0, fn_changed, 0, "What that button does. Open NOVA = the NOVA menu (S9 style: its NOVA tab)", 0},
 {"State", IT_INFO, FL_LIVE, IC_INFO, 0, 0,0, 0,0,0,0, 0, 0, "Assignments are kept in NOVA.CFG; nothing is written to camera settings", inf_fnstate},
 {"Apply at start-up", IT_TOGGLE, FL_EXP, IC_BOLT, &cfg.g9_boot, 0,0, 0,0,0,0, 0, 0, "Off (default): the functions of this page are installed only when you change one of their rows. On: at every start", 0},
 {"Operation lock", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0},
 {"Lock cursor keys", IT_TOGGLE, 0, IC_LOCK, &cfg.g9_lock_cursor, 0,0, 0,0,0,0, fn_changed, 0, "What the Operation lock function blocks; press the same Fn again to unlock", 0},
 {"Lock dials", IT_TOGGLE, 0, IC_LOCK, &cfg.g9_lock_dial, 0,0, 0,0,0,0, fn_changed, 0, "Both dials and the dial press", 0},
 {"Lock DISP.", IT_TOGGLE, 0, IC_LOCK, &cfg.g9_lock_disp, 0,0, 0,0,0,0, fn_changed, 0, 0, 0},
 {"WB / style while recording", IT_TOGGLE, FL_EXP, IC_WB_SUNNY, &cfg.g9_rec_wb, 0,0, 0,0,0,0, fn_changed, 0, "Allow the one-press WB and Photo Style functions during video recording", 0},
};
const page g9p_pg_fn = {"NOVA Fn", IC_TOUCH_APP, it_fn, N(it_fn), fn_panel, "Which camera Fn button runs which NOVA function"};

/* camera settings file */
static void cs_path(char *b) { b[0] = 0; s_cat_raw(b, "NOVACS"); b[6] = (char)('0' + cfg.g9_cs_slot / 10); b[7] = (char)('0' + cfg.g9_cs_slot % 10); b[8] = 0; s_cat_raw(b, ".BIN"); }
static int cs_ready(void) { static int r = 1; return once(&r, g9cs_init); }
static void act_cs_save(const item *it)
{
    (void)it; char f[16]; cs_path(f); int r = cs_ready();
    if (r == 0) r = g9cs_save(cfg.g9_cs_slot, cfg.g9_cs_cslots);
    if (r > 0) { st("Saved ", f); } else st("Save failed: ", err_text(r));
    menu_toast(status, 1800);
}
static void act_cs_check(const item *it)
{
    (void)it; int r = cs_ready(); if (r == 0) r = g9cs_check(cfg.g9_cs_slot);
    if (r == 0) st("File OK", 0); else st("File: ", err_text(r));
    menu_toast(status, 1800);
}
static void act_cs_delete(const item *it) { (void)it; int r = g9cs_delete(cfg.g9_cs_slot); st(r == 0 ? "File cleared" : "Delete failed: ", r ? err_text(r) : 0); menu_toast(status, 1600); }
static const char *inf_status(const item *it) { (void)it; return status[0] ? status : "-"; }
static const char *inf_csfile(const item *it) { (void)it; static char b[16]; cs_path(b); return b; }
static const item it_cs[] = {
 {"File number", IT_INT, 0, IC_SD_CARD, &cfg.g9_cs_slot, 0,0, 1,10,1,0, 0, 0, "a:\\NOVACS01.BIN .. NOVACS10.BIN", 0},
 {"Include C1-C3 slots", IT_TOGGLE, 0, IC_LAYERS, &cfg.g9_cs_cslots, 0,0, 0,0,0,0, 0, 0, "Also save the custom-mode slots", 0},
 {"Auto save + reload", IT_TOGGLE, FL_EXP, IC_SAVE, &cfg.g9_cs_auto, 0,0, 0,0,0,0, 0, 0, "Saves the camera settings to this file when they change (never while recording) and loads them when NOVA starts", 0},
 {"Save to card", IT_ACTION, 0, IC_SAVE, 0, 0,0, 0,0,0,0, act_cs_save, 0, "Reads the camera's settings (no change to the camera) and writes the file", inf_csfile},
 {"Check file", IT_ACTION, 0, IC_CHECK_CIRCLE, 0, 0,0, 0,0,0,0, act_cs_check, 0, "Validates CRC, camera model, firmware and every value, without changing anything", 0},
 {"Delete file", IT_ACTION, FL_DANGER, IC_REMOVE, 0, 0,0, 0,0,0,0, act_cs_delete, 0, "Overwrites the file with an invalid header", 0},
 {"Last result", IT_INFO, FL_LIVE, IC_INFO, 0, 0,0, 0,0,0,0, 0, 0, "Result of the last action", inf_status},
};
const page g9p_pg_camset = {"Camera settings", IC_SAVE, it_cs, N(it_cs), 0, "Shooting settings + Photo Style rows; never calibration, region or counters"};

/* ------------------------------------------------------------------ lifecycle */
void g9p_remove_all(void)
{
    slot_release(0); slot_release(1);
    if (fn_on_any) { fn_extra_set(0); g9_fnx_remove(); g9_afscope_remove(); } fn_on_any = 0; g9_fn_hold_mask = 0;
    if (ae_on) g9_ae_remove(); ae_on = 0;
    if (night_on) g9_night_remove(); night_on = 0;
}
void g9p_defaults(void)
{
    if (ae_on || night_on || fn_on_any) g9p_remove_all();
    cfg.g9_night_lcdlv = 3; cfg.g9_night_evflv = 3; cfg.g9_night_luma = 1; cfg.g9_cs_slot = 1; cfg.g9_cs_auto = 1;
    cfg.g9_lock_cursor = 1; cfg.g9_lock_dial = 1;
}
void g9p_tick(u32 now, int menu_open)
{
    static u32 slow;
    if (!booted) { booted = 1; if (cfg.g9_boot) { ae_apply(); night_apply(); fn_apply(); } }
    if (now - slow >= 150) {
        slow = now;
        if (night_on) g9_night_poll();
        if (cfg.g9_boot && !fn_on_any && ((*FN_BTN_V[0] && *FN_FN_V[0]) || (*FN_BTN_V[1] && *FN_FN_V[1]))) fn_apply();
        for (int k = 0; k < 2; k++) if (fn_slot[k] >= 0) {
            u8 cur = p_peek8(FN_MIRROR + (u32)fn_slot[k]);
            if (cur != FN_CODE[k] && cur <= 0x67 && !(cur >= 0x62 && cur <= 0x64)) {
                fn_saved[k] = cur;
                p_poke8(FN_MIRROR + (u32)fn_slot[k], FN_CODE[k]);
            }
        }
    }
    if (fn_seq != fn_seq_seen) {                             /* report Fn results from the UI task */
        fn_seq_seen = fn_seq;
        if (fn_last_r < 0 ) feat_note(fn_last_r == G9P_ERR_STATE ? "Fn: not possible in this mode" : "Fn: refused", 1500);
    }
}
