/* host/test_snap.c -- Standalone host unit test for src/snap.c (Phase 1 + Phase 2 logic).
 * Build & run:
 *   cc -O2 -Wall -Wextra -DSNAP_HOST_TEST -DSNAP_MOTOR_HOOK_READY=1 -Isrc host/test_snap.c -o /tmp/test_snap && /tmp/test_snap
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ---- Mock camera state ---- */
static uint32_t m_ticks = 1000;
static int m_recording = 0;
static int m_lens_attached = 1;
static int m_lens_wide = 25;
static int m_lens_tele = 25;
static char m_lens_name[64] = "LUMIX G 25/F1.7";
static int m_focus_pos = 1200;
static int m_focus_mode = 4; /* ST_FOCUS_AFS */
static int m_av256 = 0x600;  /* F8.0 */
static int m_plain_lv = 1;
static int m_nm_set_calls = 0;
static int m_nm_last_mode = -1;
static int m_nm_auto_apply = 1;
static char m_last_note[128] = "";
static char m_last_toast[128] = "";
static char m_card_file[2048] = "";
static int m_card_len = 0;
static int m_step_calls = 0;
static int m_motor_stalled = 0;

/* Pre-define include guards for firmware headers we are mocking */
#define GX80_STATE_H
typedef uint32_t u32; typedef int32_t i32; typedef uint16_t u16; typedef int16_t i16; typedef uint8_t u8; typedef int8_t i8;
#define K_HALF 0x01u

/* Mock plat.h */
#define PLAT_H_MOCK
static inline void p_memcpy(void *d, const void *s, u32 n) { memcpy(d, s, n); }
static inline u32  p_ticks(void) { return m_ticks; }
static inline int  p_recording(void) { return m_recording; }
static inline int  p_file_read(const char *path, void *dst, u32 max) {
    (void)path;
    if (m_card_len <= 0) return -1;
    u32 n = (u32)m_card_len < max ? (u32)m_card_len : max;
    memcpy(dst, m_card_file, n);
    return (int)n;
}
static inline int p_file_write_all(const char *path, const void *src, u32 len) {
    if (strstr(path, "SNAPCAL.CFG")) {
        if (len >= sizeof(m_card_file)) return -1;
        memcpy(m_card_file, src, len);
        m_card_file[len] = 0;
        m_card_len = (int)len;
    }
    return (int)len;
}
static inline int p_file_remove(const char *path) { (void)path; return 0; }

/* Mock gx80_state.h */
#define ST_FOCUS_MF  3
#define ST_FOCUS_AFS 4
#define ST_FOCUS_AFC 5
#define ST_FOCUS_AFF 6
static inline int st_lens_attached(void) { return m_lens_attached; }
static inline int st_lens_wide_mm(void)  { return m_lens_wide; }
static inline int st_lens_tele_mm(void)  { return m_lens_tele; }
static inline const char *st_lens_name(void) { return m_lens_name; }
static inline int st_focus_pos(void)     { return m_focus_pos; }
static inline int st_focus_mode(void)    { return m_focus_mode; }
static inline int st_av_apex256(void)    { return m_av256; }
static inline int st_fw_plain_liveview(void) { return m_plain_lv; }

/* Mock natmenu.h */
static inline int nm_init(void) { return 0; }
static inline int nm_find(u16 key) { return key == 0x030 ? 28 : -1; }
static inline int nm_get(int item) { return item == 28 ? m_focus_mode : -1; }
static inline int nm_set(int item, u16 val) {
    if (item != 28) return -1;
    m_nm_set_calls++;
    m_nm_last_mode = (int)val;
    if (m_nm_auto_apply) m_focus_mode = (int)val;
    return 1;
}

/* Mock menu.h / feat.h / i18n.h / assets.h */
enum { IT_TOGGLE, IT_CHOICE, IT_INT, IT_ACTION, IT_SUB, IT_INFO, IT_HEADER };
enum { FL_EXP = 1, FL_RESEARCH = 2, FL_DANGER = 4, FL_LIVE = 8, FL_NEW = 16 };
enum { IC_BOLT, IC_STRAIGHTEN, IC_VISIBILITY, IC_SPEED, IC_LENS, IC_INFO, IC_SAVE, IC_RESTART_ALT };
struct page;
typedef struct item {
    const char *label; u8 type, flags; i16 icon;
    int *val; const char *const *choices; int nch; int min, max, step; const char *unit;
    void (*changed)(const struct item *); const struct page *sub; const char *help;
    const char *(*info)(const struct item *);
} item;
typedef struct page { const char *title; i16 icon; const item *items; int n;
    void (*side)(const struct page *, int sel, int x, int y, int w, int h); const char *sub; } page;

static int fmt_int(char *d, int v) { return sprintf(d, "%d", v); }
static void menu_toast(const char *msg, u32 ms) { (void)ms; strncpy(m_last_toast, msg, sizeof(m_last_toast) - 1); }
static void feat_note(const char *msg, u32 ms)  { (void)ms; strncpy(m_last_note, msg, sizeof(m_last_note) - 1); }

/* Mock low-level focus motor step command */
void snap_hw_step_cmd(int delta_steps) {
    m_step_calls++;
    if (!m_motor_stalled) m_focus_pos += delta_steps;
}

/* Prevent real headers from being included when compiling snap.c directly */
#define SNAP_HOST_STUBS_LOADED
#include "../src/snap.c"

static int fails = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); fails++; } \
} while (0)

int main(void)
{
    /* 1. DOF & Aperture math */
    CHECK(snap_av256_to_f10(0) == 10, "Av 0 -> F1.0");
    CHECK(snap_av256_to_f10(0x500) == 56, "Av 0x500 -> F5.6");
    CHECK(snap_av256_to_f10(0x600) == 80, "Av 0x600 -> F8.0");
    CHECK(snap_av256_to_f10(0x900) == 220, "Av 0x900 -> F22");

    int dn = 0, df = 0, H = 0;
    snap_dof_calc(2000, 14, 0x500, &dn, &df, &H);
    CHECK(H > 2300 && H < 2400, "14mm F5.6 H ~ 2.35m");
    CHECK(dn > 1050 && dn < 1120, "14mm F5.6 @ 2m near ~ 1.08m");
    CHECK(df > 12000 && df < 14000, "14mm F5.6 @ 2m far ~ 13m");

    snap_dof_calc(0, 25, 0x600, &dn, &df, &H);
    CHECK(df == 0 && dn == H && H > 5200 && H < 5300, "25mm F8 @ INF -> H..INF");

    /* 2. Per-lens calibration record, sanitize, save & reload roundtrip */
    snap_init();
    char msg[64] = "";
    m_focus_pos = 2450;
    CHECK(snap_cal_record(2, msg, sizeof(msg)) == 0, "cal record slot 2 (2.0m)");
    CHECK(strstr(msg, "2.0m = 2450") != NULL, "cal record toast message");
    CHECK(m_card_len > 0 && strstr(m_card_file, "LUMIX G 25/F1.7") != NULL, "SNAPCAL.CFG written");

    int got = 0;
    CHECK(snap_cal_get("LUMIX G 25/F1.7", 2, &got) == 1 && got == 2450, "cal_get returns 2450");
    CHECK(snap_cal_get("LUMIX G 25/F1.7", 0, &got) == 0, "uncalibrated slot returns 0");

    /* Reload from simulated SD card */
    cal_loaded = 0; cal_count = 0;
    snap_init();
    CHECK(snap_cal_get("LUMIX G 25/F1.7", 2, &got) == 1 && got == 2450, "cal roundtrip reload");

    /* 3. MF auto-switch, closed-loop convergence & restore */
    m_focus_mode = ST_FOCUS_AFS;
    m_focus_pos = 1000;
    m_step_calls = 0;
    snap_on = 1; snap_slot = 2;
    snap_apply();
    CHECK(m_focus_mode == ST_FOCUS_MF, "snap_apply switches to MF");
    CHECK(snap_drv_state() == SNAP_DRV_WAIT_MF, "waiting for MF confirmation");
    snap_poll(m_ticks + 20, 0);
    CHECK(snap_drv_state() == SNAP_DRV_SEEKING, "enters SEEKING after MF active");

    for (int i = 0; i < 25; i++) snap_lens_hook_step();
    CHECK(snap_drv_state() == SNAP_DRV_DONE, "converged to DONE");
    CHECK(abs(m_focus_pos - 2450) <= 4, "motor arrived within +-4 steps");
    CHECK(m_step_calls > 10 && m_step_calls <= 14, "clamped proportional stepping");

    /* HUD text when active */
    char hud[80] = "";
    CHECK(snap_hud_text(hud) == 1, "HUD active");
    CHECK(strstr(hud, "SNAP 2.0m") != NULL && strstr(hud, "1.5-3.2m") != NULL, "HUD shows distance + DOF");

    /* Disable restores AFS */
    snap_on = 0;
    snap_apply();
    CHECK(m_focus_mode == ST_FOCUS_AFS, "disabling Snap restores AFS");
    CHECK(snap_hud_text(hud) == 0, "HUD hidden when off");

    /* 4. Fn shortcuts (deferred to NOVA task via snap_poll) */
    m_focus_mode = ST_FOCUS_AFS;
    CHECK(snap_fn_toggle() == 1 && snap_on == 1, "Fn toggle flags ON");
    snap_poll(m_ticks + 10, 0);
    CHECK(m_focus_mode == ST_FOCUS_MF, "Fn toggle applies MF in NOVA task");
    CHECK(snap_fn_next() == 1 && snap_slot == 3, "Fn next advances slot 2 -> 3");
    snap_poll(m_ticks + 20, 0);
    CHECK(snap_fn_toggle() == 1 && snap_on == 0, "Fn toggle flags OFF");
    snap_poll(m_ticks + 30, 0);
    CHECK(m_focus_mode == ST_FOCUS_AFS, "Fn toggle OFF restores AFS in NOVA task");

    /* 5. Stall protection */
    m_motor_stalled = 1;
    m_focus_pos = 500;
    snap_on = 1; snap_slot = 2;
    snap_apply();
    snap_poll(m_ticks + 10, 0);
    for (int i = 0; i < 20; i++) snap_lens_hook_step();
    CHECK(snap_drv_state() == SNAP_DRV_ERR, "stall triggers SNAP_DRV_ERR");
    m_motor_stalled = 0;
    snap_on = 0; snap_apply();

    /* 6. Phase 2: Full Press Snap key filter */
    m_focus_mode = ST_FOCUS_AFS;
    m_focus_pos = 1000;
    snap_fullpress = 1;
    snap_slot = 2;

    /* 6a. Slow half-press (>80ms) -> normal AF, shutter NOT suppressed */
    u32 ks[2] = { K_HALF, K_HALF };
    m_ticks = 2000; snap_key_filter(ks);
    m_ticks = 2150; ks[0] = K_HALF | SNAP_K_FULL; ks[1] = ks[0];
    snap_key_filter(ks);
    CHECK((ks[0] & SNAP_K_FULL) != 0, "slow full-press passes through for normal AF");
    ks[0] = ks[1] = 0; m_ticks = 2200; snap_key_filter(ks);

    /* 6b. Fast full-press (<=80ms) -> suppresses shutter until motor arrives, then releases & restores AFS */
    m_ticks = 3000; ks[0] = ks[1] = K_HALF; snap_key_filter(ks);
    m_ticks = 3030; ks[0] = ks[1] = K_HALF | SNAP_K_FULL; snap_key_filter(ks);
    CHECK((ks[0] & SNAP_K_FULL) == 0, "fast full-press holds shutter while seeking");
    snap_poll(m_ticks + 10, 0); /* switches to MF */
    snap_poll(m_ticks + 20, 0); /* starts seeking */
    for (int i = 0; i < 25; i++) snap_lens_hook_step();
    CHECK(snap_drv_state() == SNAP_DRV_DONE, "Full Press Snap converged");
    m_ticks = 3080; ks[0] = ks[1] = K_HALF | SNAP_K_FULL; snap_key_filter(ks);
    CHECK((ks[0] & SNAP_K_FULL) != 0, "shutter released once converged");
    m_ticks = 3120; ks[0] = ks[1] = 0; snap_key_filter(ks);
    snap_poll(m_ticks + 10, 0);
    CHECK(m_focus_mode == ST_FOCUS_AFS, "Full Press Snap restores AFS after shot");

    if (fails) {
        fprintf(stderr, "TOTAL FAILURES: %d\n", fails);
        return 1;
    }
    printf("ALL SNAP FOCUS HOST TESTS PASSED!\n");
    return 0;
}
