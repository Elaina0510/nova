/* snap.h -- Ricoh GR-style Snap Focus for Panasonic Lumix GX80/GX85 (NOVA Phase 1 + Phase 2 prep).
 *
 * Freestanding C, Thumb-2, no libc, no floating point, no 64-bit division.
 * Integrates with:
 *   - gx80_state.h : st_focus_pos(), st_focus_mode(), st_lens_attached(), st_lens_name(),
 *                    st_lens_wide_mm(), st_av_apex256(), st_recording(), st_fw_plain_liveview()
 *   - natmenu.h    : nm_set(nm_find(0x030), ST_FOCUS_MF / prev_mode) for clean MF switch & restore
 *   - feat.c       : EXTRA_ITEMS in NOVA.CFG, feat_tick() -> snap_poll(), feat_chip_text() -> snap_hud_text()
 *   - g9_fnx.c     : G9FN_SNAP_TOGGLE / G9FN_SNAP_NEXT Fn shortcuts
 *   - fw.c         : key_after() -> snap_key_filter() for Phase 2 Full Press Snap
 *   - pages.c      : Focus -> Snap focus sub-page (pg_snap with live calibration & DOF side panel)
 *   - tramp.S      : lens_tramp at 0x268668 (v1.2) -> 0x2686ec (v1.3) (guarded by SNAP_MOTOR_HOOK_READY)
 */
#pragma once
#ifndef SNAP_HOST_STUBS_LOADED
#include "plat.h"
#include "menu.h"
#endif

#define SNAP_SLOTS      6
#define SNAP_MAX_LENSES 12
#define SNAP_K_FULL     0x02u   /* full-press shutter key bit in key-scan struct ks[0] */

/* Preset distance labels and values (mm; 0 = infinity) */
extern const char *const SNAP_DIST_LABELS[SNAP_SLOTS];
extern const int SNAP_DIST_MM[SNAP_SLOTS];

/* Settings persisted via EXTRA_ITEMS in NOVA.CFG */
extern int snap_on;         /* 0 = off, 1 = active */
extern int snap_slot;       /* 0..SNAP_SLOTS-1 (1.0m, 1.5m, 2.0m, 3.0m, 5.0m, INF) */
extern int snap_hud;        /* 0 = off, 1 = show Snap distance & DOF in Live View HUD chip */
extern int snap_fullpress;  /* Phase 2: 0 = off, 1 = fast full-press in AFS snaps to preset distance */

/* Motor-drive state machine */
enum {
    SNAP_DRV_IDLE = 0,
    SNAP_DRV_WAIT_MF,   /* waiting for UI-task nm_set(Focus Mode -> MF) to take effect */
    SNAP_DRV_SEEKING,   /* closed-loop stepping towards target_pos via 0x268668 hook */
    SNAP_DRV_DONE,      /* arrived within tolerance */
    SNAP_DRV_UNCAL,     /* active lens has no calibrated stepper count for this slot */
    SNAP_DRV_NOHOOK,    /* SNAP_MOTOR_HOOK_READY == 0 (awaiting final 0x2676f6 verification) */
    SNAP_DRV_ERR        /* timeout, stall, or firmware version mismatch */
};

/* Lifecycle */
void snap_init(void);
void snap_apply(void);
void snap_poll(u32 now, int menu_open);
void snap_remove(void);

/* Fn shortcuts (UI task, called from g9_fn_run) */
int  snap_fn_toggle(void);
int  snap_fn_next(void);

/* Phase 2: Full Press Snap key filter (key task, called from fw.c key_after) */
void snap_key_filter(u32 *ks);

/* Calibration (per-lens, persisted to a:\SNAPCAL.CFG) */
int  snap_cal_get(const char *lens, int slot, int *out_pos);
int  snap_cal_record(int slot, char *msg, int max);
int  snap_cal_clear_lens(char *msg, int max);
int  snap_drv_state(void);

/* Pure integer M4/3 DOF & hyperfocal calculation (CoC = 0.015 mm; all distances in mm, 0 = infinity) */
int  snap_av256_to_f10(int av256);
void snap_dof_calc(int dist_mm, int fl_mm, int av256, int *near_mm, int *far_mm, int *hyp_mm);

/* Live View HUD chip text (returns 1 if written, 0 if inactive) */
int  snap_hud_text(char *b);

/* Lens-drive hook entry point (called from lens_tramp at 0x268668 v1.2 / 0x2686ec v1.3) */
void snap_lens_hook_step(void);
void snap_lens_hook_after(void);

/* Focus menu sub-page and dynamic info callbacks */
extern const page pg_snap;
const char *snap_inf_summary(const item *it);
