/* g9_fnx.c -- feature 6: extra Fn functions (one-press WB / Photo Style, Video Record, Rec/Playback, Operation Lock)
 * and the common NOVA Fn dispatcher g9_fn_run().  GX80 v1.2.  See g9_fnx.h and sections/feature6.md. */
#include "g9ports.h"

extern int g9_night_toggle(void);                 /* feature 3 (g9_night.c) */
extern int snap_fn_toggle(void);                  /* Snap Focus (snap.c) */
extern int snap_fn_next(void);

#define S2             0x01f5d0c8u
#define S_BASE         0x01f600c8u
#define S2_MODE        (S2 + 0x348u)              /* mode code: P 0x0b, A 0x10, S 0x11, M 0x12 */
#define S2_SUBMODE     (S2 + 0x349u)
#define S2_WB          (S2 + 0x34du)
#define S_STYLE        (S_BASE + 0x161u)
#define FW_WB_SET      0x36599cu   /* (wb): U 0x40058 (unless desc flag), S+0x140, S2+0x34d, dirty 0x2b53d6 */
#define FW_WB_AVAIL    0x3659c2u   /* (wb) -> 0 for Flash in 4K-photo / restricted modes */
#define FW_WB_MODEMEM  0x39ac40u   /* (mode, sub, wb): U 0x4009a / 0x4007d (what Q.MENU does after the setter) */
#define FW_WB_ADJLOAD  0x39ab48u   /* (wb): loads the A-B / G-M adjust of that WB into 0x1f5d424.. */
#define FW_PS_SET      0x392078u   /* (style, 0) */
#define FW_PS_OK       0x392274u   /* (style) -> 1 selectable in this mode */
#define FW_DIRTY       0x2b53d6u   /* settings shadow dirty (section 0), flushed by the UI loop */
#define FW_REDRAW      0x2bd114u   /* UI redraw request */
#define FW_RECORDING   0x294b0eu

static const u32 SIG[][2] = {
    { FW_WB_SET, 0xb5104601u }, { FW_WB_AVAIL, 0x4605b570u }, { FW_WB_MODEMEM, 0x2101ea40u }, { FW_WB_ADJLOAD, 0xf7c5b510u },
    { FW_PS_SET, 0x4c8eb570u }, { FW_PS_OK, 0xd004280au }, { FW_DIRTY, 0x2001493fu }, { FW_REDRAW, 0xb5102000u },
    { FW_RECORDING, 0x28012200u } };
static const u8 WB_CODE[11] = { 0x00, 0x01, 0x02, 0x0c, 0x03, 0x05, 0x08, 0x09, 0x0a, 0x0b, 0x0d };

static g9_fnx_cfg cfg;
static int ok_fw = 0;
static volatile u32 oplock;                       /* Operation Lock on */
static volatile u32 pulse_mask, pulse_scans;      /* key pulse in progress (key task counts it down) */
static volatile u32 pulse_t0;
static volatile u32 hold_down;                    /* hold button seen pressed by the key filter */
static volatile int hold_id = G9FN_AF_SCOPE;
volatile u32 g9_fn_hold_mask;

static u32 fw(u32 fn, u32 a0, u32 a1, u32 a2) { return p_call(fn | 1u, a0, a1, a2, 0); }

int g9_fnx_init(void)
{
    ok_fw = 0;
    for (u32 i = 0; i < sizeof SIG / sizeof SIG[0]; i++) {
        u32 a = SIG[i][0], w = (u32)p_peek16(a) | ((u32)p_peek16(a + 2) << 16);
        if (w != SIG[i][1]) return G9P_ERR_VERSION;
    }
    ok_fw = 1;
    return 0;
}
int g9_fnx_apply(const g9_fnx_cfg *c)
{
    if (!c || c->lock_cursor > 1 || c->lock_dial > 1 || c->lock_disp > 1 || c->rec_in_wb > 1) return G9P_ERR_ARG;
    p_memcpy(&cfg, c, sizeof cfg);
    if (!cfg.enable) { oplock = 0; }
    return ok_fw ? 0 : G9P_ERR_VERSION;
}
void g9_fnx_remove(void)
{
    cfg.enable = 0; oplock = 0;
    if (pulse_mask) { pulse_scans = 0; pulse_mask = 0; p_key_inject(0); }
}
int g9_fnx_oplock(void) { return (int)oplock; }

static int pasm(void) { u8 m = p_peek8(S2_MODE); return m == 0x0b || m == 0x10 || m == 0x11 || m == 0x12; }

static int set_wb(u32 wb)                         /* UI task; the Q.MENU WB handler sequence (0x3a1164..0x3a1186, 0x3a1300) */
{
    if (!pasm()) return G9P_ERR_STATE;
    if (!cfg.rec_in_wb && fw(FW_RECORDING, 0, 0, 0) != 0) return G9P_ERR_STATE;
    if (fw(FW_WB_AVAIL, wb, 0, 0) == 0) return G9P_ERR_STATE;
    if (p_peek8(S2_WB) == wb) return 1;
    fw(FW_WB_SET, wb, 0, 0);
    fw(FW_WB_MODEMEM, p_peek8(S2_MODE), p_peek8(S2_SUBMODE), p_peek8(S2_WB));
    fw(FW_WB_ADJLOAD, p_peek8(S2_WB), 0, 0);
    fw(FW_DIRTY, 0, 0, 0);
    fw(FW_REDRAW, 0, 0, 0);
    return 1;
}
static int set_style(u32 st)                      /* UI task; the Q.MENU style handler sequence (0x3a1134..0x3a1148, 0x3a1300) */
{
    if (!cfg.rec_in_wb && fw(FW_RECORDING, 0, 0, 0) != 0) return G9P_ERR_STATE;
    if (fw(FW_PS_OK, st, 0, 0) == 0) return G9P_ERR_STATE;      /* mode with a fixed style, or 8/9 not unlocked */
    if (p_peek8(S_STYLE) == st) return 1;
    fw(FW_PS_SET, st, 0, 0);
    fw(FW_DIRTY, 0, 0, 0);
    fw(FW_REDRAW, 0, 0, 0);
    return 1;
}
static int pulse(u32 mask)                        /* press a camera button for ~120 ms through NOVA's key injection */
{
    if (pulse_mask) return G9P_ERR_STATE;
    pulse_mask = mask; pulse_scans = 12; pulse_t0 = p_ticks();
    p_key_inject(mask);
    return 1;
}

int g9_fnx_run(int id, int pressed)
{
    if (!ok_fw || !cfg.enable) return G9P_ERR_STATE;
    if (pulse_mask && p_ticks() - pulse_t0 > 300) { pulse_mask = 0; pulse_scans = 0; p_key_inject(0); }   /* key filter not wired */
    if (!pressed) return 0;                       /* all extra functions act on the press */
    if (id >= G9FN_WB_AWB && id <= G9FN_WB_KELVIN) return set_wb(WB_CODE[id - G9FN_WB_AWB]);
    if (id >= G9FN_PS_STANDARD && id <= G9FN_PS_CINELIKE_V) return set_style((u32)(id - G9FN_PS_STANDARD));
    switch (id) {
    case G9FN_VIDEO_REC: return pulse(K_MOVIE);
    case G9FN_REC_PLAY:  return pulse(K_PLAY);
    case G9FN_OP_LOCK:   oplock = !oplock; return 1;
    case G9FN_SNAP_TOGGLE: return snap_fn_toggle();
    case G9FN_SNAP_NEXT:   return snap_fn_next();
    default: return G9P_ERR_ARG;
    }
}

int g9_fn_run(int id, int pressed)
{
    switch (id) {
    case G9FN_NONE: return 0;
    case G9FN_AF_SCOPE: return pressed ? g9_afscope_press() : g9_afscope_release();
    case G9FN_NIGHT_MODE: return pressed ? g9_night_toggle() : 0;
    default: return g9_fnx_run(id, pressed);
    }
}
static u32 fn_job(u32 id, u32 pressed, u32 a2, u32 a3) { (void)a2; (void)a3; return (u32)g9_fn_run((int)id, (int)pressed); }
int g9_fn_queue(int id, int pressed) { return p_ui_call((u32)&fn_job, (u32)id, (u32)pressed, 0, 0); }
void g9_fn_set_hold_id(int id) { hold_id = id; }

void g9_fnx_key_filter(u32 *ks, u32 hold_mask)    /* key task, right after the firmware's scan (fw.c key_after) */
{
    u32 raw = ks[0];
    if (hold_mask) {                              /* release of a hold function: the Fn hook only reports presses */
        if (raw & hold_mask) hold_down = 1;
        else if (hold_down) { hold_down = 0; g9_fn_queue(hold_id, 0); }
    }
    if (pulse_mask && pulse_scans && --pulse_scans == 0) { pulse_mask = 0; p_key_inject(0); }
    if (oplock && cfg.enable) {
        u32 drop = 0;
        if (cfg.lock_cursor) drop |= K_UP | K_DOWN | K_LEFT | K_RIGHT;
        if (cfg.lock_dial)   drop |= K_DIAL;
        if (cfg.lock_disp)   drop |= K_DISP;
        ks[0] &= ~drop; ks[1] &= ~drop;
        if (cfg.lock_dial) { *(volatile i16 *)((u8 *)ks + 0x26) = 0; *(volatile i16 *)((u8 *)ks + 0x2a) = 0; }
    }
}
