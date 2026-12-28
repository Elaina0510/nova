#pragma once
#include "plat.h"
#include "looks.h"
typedef struct {
    /* slim (phase 1): fields of removed features (intervalometer, bracketing, focus tools, WB shift, live analysis, info bar,
     * meters, zebra / peaking / keep-awake, Fn button for NOVA, grain size) and never-used fields are gone. emu.py reads
     * this struct's field order from this header. */
    int look, look_strength, look_sat, look_colour;                  /* looks */
    int t_contrast, t_shadows, t_highlights, t_black, t_white, t_mid;  /* tone tuner, -50..50 (black/white 0..30) */
    int hud, splash;
    int vq, br4k;                                                    /* video quality override index, 4K bitrate index */
    int lut, live;                                                   /* Live LUT index+1, instant engine */
    int cam_accent, alc_off, rec_frame2, cinelike, touch;
    int cm_s0, cm_s1, cm_s2, cm_s3, cm_s4, cm_s5, cm_s6, cm_s7;      /* colour mixer: saturation % per band (red, orange, yellow, green, cyan, blue, violet, magenta) */
    int cm_h0, cm_h1, cm_h2, cm_h3, cm_h4, cm_h5, cm_h6, cm_h7;      /* colour mixer: hue shift per band */
    int rec_limit_off, open_gate;                                    /* video */
    int guides, guide_color, guide_dim, safe;                        /* overlays */
    int theme, opacity, open_combo;                                  /* interface */
    int film_var, grain, texture, lmonod;                            /* build 2: film variant, stills grain (0 film default, 1 off, 2..4 low..high), video texture, L.Mono D */
    int c24, sscan, sscan_hz, ecm;                                   /* 4K 24p mode, Synchro Scan on + frequency (Hz x 100), EC in M */
    int grain_type;                                                  /* G9G: stills grain type, 0 Lumix, 1 Rough */
    int lang;                                                        /* phase 4: 0 = camera language, else a NOVA language */
    /* G9P: G9 feature ports (g9menu.c); NOVA.CFG keys g9_* (G9P_CFG_ITEMS) */
    int g9_minss, g9_minss_flash, g9_isolo, g9_isohi, g9_isohiv, g9_eo_multi, g9_eo_centre, g9_eo_spot;
    int g9_night_lcd, g9_night_lcdlv, g9_night_evf, g9_night_evflv, g9_night_luma;
    int g9_af_mag, g9_af_hold, g9_af_disp, g9_af_force;
    int g9_fna_btn, g9_fna_fn, g9_fnb_btn, g9_fnb_fn, g9_lock_cursor, g9_lock_dial, g9_lock_disp, g9_rec_wb;
    int g9_cs_slot, g9_cs_cslots, g9_boot, g9_cs_auto;   /* b21 (F.43): camera settings auto-saved and reloaded at start */
} config;
/* G9P: {name, min, max} of the G9 port settings, saved / loaded with CFG_ITEMS (feat.c) */
#define G9P_CFG_ITEMS(X) X(g9_minss,0,43) X(g9_minss_flash,0,1) X(g9_isolo,0,16) X(g9_isohi,0,22) X(g9_isohiv,0,22) X(g9_eo_multi,-6,6) X(g9_eo_centre,-6,6) X(g9_eo_spot,-6,6) \
    X(g9_night_lcd,0,1) X(g9_night_lcdlv,1,5) X(g9_night_evf,0,1) X(g9_night_evflv,1,5) X(g9_night_luma,0,1) X(g9_af_mag,0,3) X(g9_af_hold,0,1) X(g9_af_disp,0,2) X(g9_af_force,0,1) \
    X(g9_fna_btn,0,9) X(g9_fna_fn,0,29) X(g9_fnb_btn,0,9) X(g9_fnb_fn,0,29) X(g9_lock_cursor,0,1) X(g9_lock_dial,0,1) X(g9_lock_disp,0,1) X(g9_rec_wb,0,1) \
    X(g9_cs_slot,1,10) X(g9_cs_cslots,0,1) X(g9_boot,0,1) X(g9_cs_auto,0,1)
extern config cfg;
extern int film_wb_on, wb_shift_ab, wb_shift_gm;   /* per-film characteristic WB shift + user A/B & G/M fine-tune */
extern int cm_l[8];                                /* HSL luminance shift per band (-50..50, applied via 9x9x9 3D LUT) */
extern int still_border, still_date, still_date_style, still_glow, still_glow_str;   /* stills JPEG border, date, glow */
extern int live_nd, live_nd_auto;                  /* Live ND (Multi Exp.): 0 Off, 1..5 = ND4..ND64; auto shoot */
void feat_apply_livend(void);
void feat_init(void);
void feat_apply_look(void);          /* installs tone record(s) and colour for cfg.look */
void feat_look_defer(void);          /* b28: set from the menu, applied by NOVA's tick after the hand-back */
int  feat_look_defer_pending(void);
void feat_apply_rec_limit(void);
void feat_tick(u32 now_ms, int menu_open);         /* periodic work */
/* HUD elements (ovl.c places them; each draws into its own sprite, local coordinates) */
#define FEAT_CHIP_TEXT 80          /* size of the buffer handed to feat_chip_text */
int  feat_chip_text(char *b);         /* 0 = nothing to show, 1 look status, 2 start-up message, 3 note */
void feat_draw_chip(int w, int h, const char *text, int kind);
u32  feat_guide_colour(void); int feat_guide_lines(int x0, int y0, int x1, int y1, int *a, int *b);
void feat_note(const char *msg, u32 ms);      /* a message while the menu is closed (shown in the chip) */
int  feat_lut_table(int idx, u8 *dst);        /* 9x9x9 table of LUT idx (pack, built-in, .GX3, .cube); 1 = ok */
int  feat_vlog_companion(int look);           /* built-in LUT a V-Log film loads with it (-1 = none) */
/* Real Time LUT model: LUT + base + opacity (feat.c) */
void feat_lut_select(int lut1);               /* 1-based, 0 = off; applies the base rules */
int  feat_lut_base(int idx); int feat_lut_is_card(int idx); void feat_lut_set_base(int idx, int vlog);
int  feat_lut_hw_table(int idx, u8 *dst);     /* the table before opacity, base composed in */
int  feat_lut_preview(int idx, u8 *dst);      /* at the current opacity; returns the base (1 V-Log) or -1 */
/* favourites (film shelf "FAVORITES" tab and Live LUT "Favourites" category): persisted in NOVA.CFG */
int  fav_film(int idx); void fav_film_toggle(int idx);      /* idx = 1-based look index (1..look_count()) */
int  fav_lut(int lutidx); void fav_lut_toggle(int lutidx);  /* lutidx = 0-based index into lut_name[] */
int  fav_lut_count(void);
#define MAX_LUT_FAV 48
/* recently loaded films: persisted in NOVA.CFG so the RECENT shelf survives a power cycle */
int  feat_recent_count(void); int feat_recent_get(int i); void feat_recent_add(int f); void feat_recent_touch(void);
void feat_film_loading(void);
int  feat_looks_toggle(int defer);            /* home AF/AE shortcut: unload film+LUT or restore previous pair */
int  feat_looks_can_restore(void);
const u8 *feat_vlog_preview(void);           /* 256 entries: chart code -> V-Log record output (preview only) */                 /* the shelf is about to load a film */
void feat_screenshot(void);          /* NOVA_TEST build only */
void feat_apply_camui(void);
void feat_apply_native(void);
void feat_apply_video(void); void feat_apply_assist(void);
void feat_apply_engine(void);
/* build 2 */
int  feat_film_is_lut(int lk); int feat_film_nvar(int lk); const char *feat_film_var_name(int lk, int var);
int  feat_film_lut_index(int lk, int var); int feat_film_table(int lk, int var, u8 *dst); int feat_film_curve_y(const u8 *tab, int s, int x14);
int  feat_hw_table(u8 *dst);
int  feat_grain_level(void); void feat_grain_changed(void); void feat_stillfx_changed(void);
void feat_apply_sscan(void); void feat_apply_ecm(void); int feat_sscan_text(char *b);
void feat_webcam_toggle(void); const char *feat_webcam_text(void); int feat_webcam_running(void);                /* Live LUT, instant tone/saturation, WB shift: publishes a new plan for the push hook */
#define MAXLUT 340
extern int n_luts; extern char lut_name[MAXLUT][20]; extern unsigned char lut_group[MAXLUT];
void feat_ip_edit(u8 *image, u32 type);
void feat_splash(u32 now_ms);
void feat_save(void); void feat_load(void); void feat_defaults(void);
void feat_reset_all(void); const char *feat_cfg_state(void); const char *feat_boot_note(void); void feat_autosave_tick(u32 now, int open);   /* slim phase 2: automatic NOVA.CFG */
#define NOVA_SCRATCH 6144                                 /* build 3: one file scratch for NOVA.CFG save/load, s9 My Menu persist, camset verify (all in NOVA's task, never at once) */
extern char nova_scratch[NOVA_SCRATCH];
#define MAX_USER_LOOKS 12
extern int n_user_looks;
const look *look_get(int idx1);              /* 1-based: built-in library first, then looks read from the card */
int  look_count(void);
int  look_curve_y(int look, int x14);
int  tone_active(void); int mixer_active(void); int hsl_luma_active(void);
extern u32 nova_raw_keys(void);       /* output 0..16384 of the selected look for input 0..16384 (for the preview) */
const char *feat_status(void);
/* firmware facts (v1.2) */
#define FW_DESC_TABLE   0x599e1c
#define FW_FAMILY_TABLE 0x59a254
#define FW_FAMILY_SIZE  0x13e
#define FW_SETTINGS     0x20709b8
#define FW_HOLDER       0x206ed64
