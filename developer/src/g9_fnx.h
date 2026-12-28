/* g9_fnx.h -- feature 6: G9 Fn functions the GX80 lacks, as NOVA Fn functions (pass nightG9F-FN).
 * Findings: sections/feature6.md.  Dispatcher: g9_fn_run(id, pressed).
 *
 * Context: g9_fn_run runs in the camera's UI task (the native.c Fn hook handler runs there).  From NOVA's own task use
 * g9_fn_queue(id, pressed) (p_ui_call).  Firmware setters are called exactly as the Q.MENU handler 0x3a0ce8 does.
 * The Fn hook (0x217e3a) only sees presses: for "hold" functions NOVA's key-scan hook must report the release, either by
 * calling g9_fnx_key_filter() from key_after() (preferred: also implements Operation Lock and key-pulse release) or by
 * calling g9_fn_queue(id, 0) itself.
 */
#pragma once
#include "plat.h"

enum g9_fnx_id {
    /* one-press White Balance (G9 Fn 0x73-0x81, 0xb7); value = GX80 WB code (Q.MENU list 0x1d20bec) */
    G9FN_WB_AWB = 16,           /* WB 0x00  (G9 0x73; G9 AWBc 0x81 / AWBw 0xb7 have no GX80 equivalent) */
    G9FN_WB_DAYLIGHT,           /* 17: 0x01 (G9 0x74) */
    G9FN_WB_CLOUDY,             /* 18: 0x02 (G9 0x75) */
    G9FN_WB_SHADE,              /* 19: 0x0c (G9 0x76) */
    G9FN_WB_INCANDESCENT,       /* 20: 0x03 (G9 0x77) */
    G9FN_WB_FLASH,              /* 21: 0x05 (G9 0x78) -- refused where the firmware greys it (0x3659c2) */
    G9FN_WB_WHITESET1,          /* 22: 0x08 (G9 0x79) */
    G9FN_WB_WHITESET2,          /* 23: 0x09 (G9 0x7a) */
    G9FN_WB_WHITESET3,          /* 24: 0x0a (G9 0x7b) */
    G9FN_WB_WHITESET4,          /* 25: 0x0b (G9 0x7c) */
    G9FN_WB_KELVIN,             /* 26: 0x0d (G9 Color Temperature 1-4 0x7d-0x80; the GX80 has one Kelvin value U 0x4005a) */
    /* one-press Photo Style (G9 Fn 0x82-0x8e); value = GX80 style 0..9 */
    G9FN_PS_STANDARD = 32,      /* 32: 0 (G9 0x82) */
    G9FN_PS_VIVID,              /* 33: 1 (G9 0x83) */
    G9FN_PS_NATURAL,            /* 34: 2 (G9 0x84) */
    G9FN_PS_MONOCHROME,         /* 35: 3 (G9 0x85) */
    G9FN_PS_LMONOCHROME,        /* 36: 4 (G9 0x86) */
    G9FN_PS_SCENERY,            /* 37: 5 (G9 0x87) */
    G9FN_PS_PORTRAIT,           /* 38: 6 (G9 0x88) */
    G9FN_PS_CUSTOM,             /* 39: 7 (G9 Custom1 0x89; Custom2-4 do not exist on the GX80) */
    G9FN_PS_CINELIKE_D,         /* 40: 8 (G9 0x8d) -- only where the firmware allows it (native.c cinelike_enable) */
    G9FN_PS_CINELIKE_V,         /* 41: 9 (G9 0x8e) -- idem */
    /* key-level functions */
    G9FN_VIDEO_REC = 48,        /* G9 0xab: pulse the movie button (start / stop) */
    G9FN_REC_PLAY,              /* 49: G9 0x2d: pulse the playback button (rec <-> playback) */
    G9FN_OP_LOCK,               /* 50: G9 0x3b: toggle Operation Lock (cursor keys / dials / DISP, see cfg.lock_mask) */
    G9FN_SNAP_TOGGLE,           /* 51: NOVA Snap Focus toggle (ON/OFF) */
    G9FN_SNAP_NEXT,             /* 52: NOVA Snap Focus cycle distance slot */
    G9FN_EXTRA_END
};

typedef struct {
    u8  enable;                 /* 0 off, 1 on */
    u8  lock_cursor;            /* Operation Lock drops: 1 = cursor keys (K_UP/K_DOWN/K_LEFT/K_RIGHT) */
    u8  lock_dial;              /* 1 = both dials (key-scan deltas +0x26/+0x2a) and the dial press K_DIAL */
    u8  lock_disp;              /* 1 = DISP. (K_DISP) */
    u8  rec_in_wb;              /* 0 = WB / style Fn refused while recording (default), 1 = allowed (GUESS: Q.MENU allows it) */
} g9_fnx_cfg;

int  g9_fnx_init(void);                          /* 0 = v1.2 code signatures match */
int  g9_fnx_apply(const g9_fnx_cfg *c);
void g9_fnx_remove(void);                        /* drops Operation Lock and any key pulse in progress */
int  g9_fnx_run(int id, int pressed);            /* UI task: extra ids 16..; returns 1 done, 0 nothing, <0 refused */
int  g9_fnx_oplock(void);                        /* 1 = Operation Lock active */
/* call from NOVA's key hook (fw.c key_after, key task, ~100 Hz) BEFORE NOVA's own handling, with the key-scan struct;
 * hold_mask = raw key bit of the Fn button that carries a hold function (AF scope in hold mode), 0 = none */
void g9_fnx_key_filter(u32 *ks, u32 hold_mask);
/* raw key bit of the Fn button whose NOVA function is a hold function (set by the menu layer; 0 = none).
 * One-line integration in mod/src/fw.c key_after(), directly after the heartbeat check line
 * ("if (++S.heartbeat > 150) { ... return; }") and before "if (lv_on && ...)":
 *     g9_fnx_key_filter(ks, g9_fn_hold_mask); raw = ks[0];
 * (plus #include "g9ports.h" at the top of fw.c). */
extern volatile u32 g9_fn_hold_mask;

/* common dispatcher for all NOVA Fn ids (enum g9_fn_id in g9ports.h + the ids above).  UI task only. */
int  g9_fn_run(int id, int pressed);
int  g9_fn_queue(int id, int pressed);           /* any task: p_ui_call(g9_fn_run); ticket > 0 or < 0 */
void g9_fn_set_hold_id(int id);                  /* id that g9_fnx_key_filter reports as released (default G9FN_AF_SCOPE) */
