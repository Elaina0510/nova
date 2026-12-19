/* g9menu.h -- G9P (build 3, part C): NOVA menu glue for the G9 feature ports (src/g9_*.c, map/g9-ports.md).
 * pages.c includes this header and splices the G9P_*_ITEMS rows into its pages; everything else lives in g9menu.c.
 * Settings are cfg.g9_* (feat.h), saved as NOVA.CFG keys g9_* (G9P_CFG_ITEMS in feat.h).
 *
 * Install policy (as for grain): nothing is patched at start-up unless "Apply at start-up" (g9_boot) is on; a feature is
 * installed when its row is changed in the menu.  Remove = exact restore (each module's g9x_remove). */
#pragma once
#include "menu.h"

/* NOVA Fn: two assignments A / B, each = one physical Fn button + one NOVA function.  They use the firmware's spare
 * no-action function codes 0x63 / 0x64 (map/system-events-settings.md §5.4/5.5; 0x62 stays "open NOVA"), written to the
 * Fn table's RAM working copy only (never U 0x400df..), dispatched by native.c's Fn hook (0x217e3a) -> g9p_fn_code(). */
#define G9P_FN_CODE_A 0x63
#define G9P_FN_CODE_B 0x64
#define G9P_FN_OPEN_NOVA 0x7f0           /* slim: NOVA Fn function "Open NOVA" (handled in g9menu.c, never passed to g9_fn_run) */
#define G9P_FN_N 28                      /* entries of the NOVA Fn function list (0 None .. 27 Open NOVA) */
void nova_request_open(void);           /* fw.c: open NOVA's menu from any task (only flags NOVA's task) */
int  g9p_fn_code(int code);              /* UI task (native.c nv_fn_filter): 1 = handled */
int  g9p_fn_id(int idx);                 /* function-list index -> g9 Fn id (G9FN_*, 0x41..0x45 rating), 0 = none */

void g9p_defaults(void);                 /* feat_defaults(): default values (+ remove everything when installed) */
void g9p_tick(u32 now, int menu_open);   /* feat_tick(): polls, deferred rating job, start-up apply */
void g9p_remove_all(void);
const char *g9p_status(void);

/* handlers + sub-pages referenced from pages.c */
void g9p_ae_changed(const item *it);
void g9p_night_changed(const item *it);
extern const page g9p_pg_eo, g9p_pg_night, g9p_pg_afscope, g9p_pg_fn, g9p_pg_camset;
extern const char *const G9P_MINSS[]; extern const char *const G9P_ISOLO[]; extern const char *const G9P_ISOHI[];
#define G9P_N_MINSS 44
#define G9P_N_ISOLO 17
#define G9P_N_ISOHI 23
const char *g9p_inf_night(const item *it); const char *g9p_inf_fn(const item *it);

/* rows spliced into pages.c (one line per page) */
#define G9P_EXPO_ITEMS \
 {"Auto ISO", IT_HEADER, 0, -1, 0,0,0,0,0,0,0,0,0,0,0}, \
 {"Min. shutter speed", IT_CHOICE, FL_EXP, IC_SHUTTER_SPEED, &cfg.g9_minss, G9P_MINSS, G9P_N_MINSS, 0,0,0,0, g9p_ae_changed, 0, "P / A photo with Auto ISO: slowest shutter before ISO goes up (AUTO = camera: 1/60, 1/f above 60 mm). Camera ISO Limit Set must be OFF", 0}, \
 {"ISO Auto min. (photo)", IT_CHOICE, FL_EXP, IC_ISO, &cfg.g9_isolo, G9P_ISOLO, G9P_N_ISOLO, 0,0,0,0, g9p_ae_changed, 0, "ISO Auto lower limit: lowest ISO Auto ISO uses for photos (camera: 200; 100/125/160 = extended low ISO)", 0}, \
 {"ISO Auto max. (photo)", IT_CHOICE, FL_EXP, IC_ISO, &cfg.g9_isohi, G9P_ISOHI, G9P_N_ISOHI, 0,0,0,0, g9p_ae_changed, 0, "ISO Auto upper limit: highest ISO for photos (camera: 3200). Camera ISO Limit Set must be OFF, or it overrides this", 0}, \
 {"ISO Auto max. (video)", IT_CHOICE, FL_EXP, IC_ISO, &cfg.g9_isohiv, G9P_ISOHI, G9P_N_ISOHI, 0,0,0,0, g9p_ae_changed, 0, "ISO Auto upper limit for video (Creative Video) (also moves the i.ISO ceiling). No video lower limit: not safely portable", 0}, \
 {"Exposure offset adjust", IT_SUB, FL_EXP, IC_EXPOSURE, 0, 0,0, 0,0,0,0, 0, &g9p_pg_eo, "Per metering mode, 1/6 EV steps up to +-1 EV, on top of exposure compensation", 0}

#define G9P_FOCUS_ITEMS \
 {"AF point scope", IT_SUB, FL_EXP, IC_FILTER_CENTER_FOCUS, 0, 0,0, 0,0,0,0, 0, &g9p_pg_afscope, "Enlarges the AF area on an Fn press (MF, or AFS + AF+MF with AF locked). Assign it in Interface > NOVA Fn", 0}

#define G9P_DISP_ITEMS \
 {"Night mode", IT_SUB, FL_EXP, IC_BRIGHTNESS_6, 0, 0,0, 0,0,0,0, 0, &g9p_pg_night, "Monitor and viewfinder in red to keep your eyes dark-adapted; separate for monitor and LVF", g9p_inf_night}, \
 {"NOVA Fn", IT_SUB, FL_EXP, IC_TOUCH_APP, 0, 0,0, 0,0,0,0, 0, &g9p_pg_fn, "Put a NOVA function (one-press WB / style, AF scope, night mode, open NOVA ...) on a camera Fn button", g9p_inf_fn}

#define G9P_TOOLS_ITEMS \
 {"Save / restore camera settings", IT_SUB, FL_EXP, IC_SAVE, 0, 0,0, 0,0,0,0, 0, &g9p_pg_camset, "Camera settings to a file on the card (NOVACSnn.BIN) and check it", 0}
