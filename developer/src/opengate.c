/* opengate.c — NOVA open gate (GX80 firmware v1.2): 4:3 24p movie from the full-height sensor readout.
 * Findings: map/video-fix.md (§§23–30), map/sensor-readout-handoff.md. RAM-only; every site is checked against its
 * v1.2 bytes before anything is written; everything is restored by og_set(OG_OFF) or a power cycle.
 *
 * Chain (all proven on the camera, build 15/21):
 *  - qid 0x28 (Rec Quality 4K 24p) -> key 0x94 (0x32b508): the firmware's own 3328x2496 4:3 24.00p key, engine mode 41,
 *    encoder entry 21; not a 4K-Photo key (key 0x7c stayed 29.97-labelled and stopped after ~4 s). 23.976: key 0x94's
 *    key-table row (postboot2 0x1037c44/48) 41 -> 46 = entry 26.
 *  - "pro" range of 0x2d7340 cut (0x2d734a) so key 0x94 gets AAC like a normal movie key.
 *  - 0x36bc7a: movie aspect 0x100 for qid 0x28; 0xfa7fa: capture-window 16:9 request -> 4:3 index.
 *  - sensor: the 24p full-width set of expo.c (camera id 0x0d -> row 14 -> LVM 35, sensor drive id 0x40000024, timing
 *    row 21 at 24.000 / 23.976) with sensor mode 1 (full-height descriptor) = c24_full, and the sensor's own window in
 *    driver case 5 (0x1090f8): movw first row / last row / N-1 / N at 0x1091fa / 0x109200 / 0x10920a / 0x109216.
 *  - capture request 4128x3096 (0xf97a4 width movw, 0xf98dc 4:3 height movw): 307 Mpx/s at 24p; the full 4592x3448
 *    (380 Mpx/s) loses the bottom of many frames (pipeline throughput), 4128x3096 is clean (owner).
 * og24_allow: 6 = 24.00 (default), 7 = 23.976, 4 / 5 = internal fallback without the sensor/window part (3650x2740,
 * 24.00 / 23.976), 0 = refused. og_win_w / og_win_h, og_fh_start / og_fh_end / og_fh_n: tunable over USB (write through
 * the CPU, then switch the open gate off/on). og_uv ("Ultraviolet"): even start row = swapped Bayer phase. */
#include "plat.h"

enum { OG_OFF = 0, OG_43 = 1 };
int c24_fw_raw(int on, int exact24); extern int c24_full;
int c24_state_get(void);

typedef struct { u32 addr; u8 n; u8 orig[4]; u8 val[4]; } og_w;
static int og_match(u32 a, const u8 *b, u32 n) { for (u32 i = 0; i < n; i++) if (p_peek8(a + i) != b[i]) return 0; return 1; }
static void og_put(u32 a, const u8 *b, u32 n) { if (!og_match(a, b, n)) p_code_patch(a, b, n); }

static const og_w GC[] = {
    { 0x0032b508, 2, {0x79,0x20}, {0x94,0x20} },   /* qid 0x28 -> key 0x94 */
    { 0x0036bc7a, 2, {0x4a,0x28}, {0x28,0x28} },   /* movie aspect 0x100 for qid 0x28 */
    { 0x000fa7fa, 2, {0x02,0x20}, {0x00,0x20} },   /* capture window: 16:9 request -> 4:3 index */
    { 0x002d734a, 2, {0x11,0x28}, {0x09,0x28} },   /* "pro" range 0x89..0x92: key 0x94 -> AAC */
};
typedef struct { u32 addr; u8 orig[4]; } og_h;
static const og_h GH[2] = {
    { 0x002639b6, {0x10,0xb5,0x1d,0xf0} },          /* rec aspect fallback -> b.w og_rec_aspect_hook */
    { 0x000f97d4, {0x41,0xf2,0x20,0x01} },          /* disp size (4128,2322) -> b.w og_disp_height_tramp */
};
static const og_w G23[] = {                         /* 23.976: key 0x94 -> engine mode 46 (entry 26) */
    { 0x01037c44, 4, {41,0,0,0}, {46,0,0,0} },
    { 0x01037c48, 4, {41,0,0,0}, {46,0,0,0} },
};
/* sensor window (case 5) and capture request: movw sites, register, original bytes */
static const u32 FH_ADDR[6] = { 0x001091fa, 0x00109200, 0x0010920a, 0x00109216, 0x000f97a4, 0x000f98dc };
static const u8 FH_RD[6] = { 0, 0, 1, 7, 7, 0 };
static const u8 FH_ORIG[6][4] = { {0x40,0xf2,0xa1,0x10}, {0x40,0xf6,0x55,0x40}, {0x40,0xf6,0xc5,0x21}, {0x40,0xf6,0xc6,0x27},
                                  {0x41,0xf2,0xf0,0x17}, {0x40,0xf6,0x78,0x50} };
#define NA(a) (sizeof (a) / sizeof (a)[0])

volatile u32 og24_allow = 8;
volatile u32 og_fh_start = 0x23, og_fh_end = 0xde3, og_fh_n = 0xdce, og_win_w = 4128, og_win_h = 3096;
/* v6 (b36): kind 8 = 16:9 full width from the stock 4K-Photo readout row (sensor mode 1, sub-table untouched). The
 * row window stays the camera's own 4K-Photo window (417..3157, N 2758 = ~2741 rows, 4592 wide), the capture request
 * is 4592x2584 (285 Mpx/s at 24p, inside the 307 clean line that killed the 4:3 4592x3448 attempt at 380). The request
 * therefore crops 2584 rows out of a stock-height readout: no GUESSed sub-table heights (that is what v1/v2 died on). */
/* v8: the v7 run read the camera's own 4K-Photo window (417..3157, ~2741 rows) and asked for 2584 rows out of it; the
 * capture filled the frame from above that content and left black at the bottom. Take the 4:3 open-gate row window
 * instead (35..3555, N 3534 - the geometry that reads clean at 24p and whose picture is framed correctly) and only
 * shrink the request to 16:9: the pipeline then crops 2584 rows out of the full-height readout. */
volatile u32 og169_w = 4592, og169_h = 2584, og169_first = 0x23, og169_last = 0xde3, og169_n = 0xdce;
int og_uv;
static int applied, kind;

static void enc_movw(u8 *o, u32 rd, u32 imm)
{
    u32 h1 = 0xf240u | (((imm >> 11) & 1u) << 10) | ((imm >> 12) & 0xfu), h2 = (((imm >> 8) & 7u) << 12) | (rd << 8) | (imm & 0xffu);
    o[0] = (u8)h1; o[1] = (u8)(h1 >> 8); o[2] = (u8)h2; o[3] = (u8)(h2 >> 8);
}
static void enc_bw(u8 *o, u32 from, u32 to, int link)
{
    u32 imm = (to & ~1u) - (from + 4u);
    u32 s = (imm >> 24) & 1u, j1 = ((imm >> 23) & 1u) ^ s ^ 1u, j2 = ((imm >> 22) & 1u) ^ s ^ 1u;
    u32 h1 = 0xf000u | (s << 10) | ((imm >> 12) & 0x3ffu);
    u32 h2 = (link ? 0xd000u : 0x9000u) | (j1 << 13) | (j2 << 11) | ((imm >> 1) & 0x7ffu);
    o[0] = (u8)h1; o[1] = (u8)(h1 >> 8); o[2] = (u8)h2; o[3] = (u8)(h2 >> 8);
}
static int fh_ok(void)
{
    return (og_fh_start & 1u) && og_fh_end > og_fh_start && og_fh_n < 0xfff0u
        && og_win_w >= 2000u && og_win_w <= 4592u && og_win_h >= 1500u && og_win_h <= 3448u && !(og_win_w & 1u) && !(og_win_h & 1u);
}
/* v13: v12 keyed the request height on the dial, which fixed P but not the other stills dials (M, A and the rest showed
 * the same squeezed live view): the stills live view is not derived from our request at all, it draws the sensor window
 * we patched into driver case 5. So the whole six-instruction window goes back to the camera's own values whenever the
 * dial is not Creative Video (0x11), and is written again on the way back. Everything else Open Gate writes - the readout
 * row re-point, sensor mode 1, the capture key, the display/aspect hooks - stays applied, so there is no tear-down and no
 * two-tick wait. */
/* v14: the S dial reads 0x11 in D_MODE (0x01f5d410) exactly like Creative Video does, so "dial == 0x11" kept the 16:9
 * window up in S and squeezed its live view. The Creative-Video capability record tells them apart: 0x01f56a58 byte 2 is
 * 1 for Creative-Video records only (expo.c uses the same byte to qualify Synchro Scan). */
/* v15: only the Creative-Video record flag is left. D_MODE can never be part of the test: it carries the exposure mode
 *(0x0b P / 0x10 A / 0x11 S / 0x12 M), so a video dial in Auto/A/M read something else and lost the window (owner test:
 * video Auto/M/Av showed 4:3 while video S was wide). Stills records do not carry this flag - proven by the stills S
 * dial (which also reads D_MODE 0x11) being fine once the flag test came in. */
static int og_video_dial(void) { return p_peek8(0x01f56a58u + 2) == 1; }
int og_video_ok(void) { return og_video_dial(); }
static int og169_video = 1;
static int og169_ok(void)                           /* the kind-8 geometry has to be sane before anything is written */
{
    return (og169_first & 1u) && og169_last > og169_first && og169_n < 0xfff0u
        && og169_last - og169_first + 1u >= og169_h && og169_n >= og169_h
        && og169_w >= 2000u && og169_w <= 4592u && og169_h >= 1500u && og169_h <= 3448u && !(og169_w & 1u) && !(og169_h & 1u);
}
static void fh_write(void)                          /* write the six movw from the current variables */
{
    u32 w = og_win_w, h = og_win_h, s = og_fh_start, e = og_fh_end, n = og_fh_n;
    if (kind == 8) { w = og169_w; h = og169_h; s = og169_first; e = og169_last; n = og169_n; }
    u32 v[6] = { og_uv ? s - 1u : s, e, n - 1u, n, w, h }; u8 b[4];
    for (u32 i = 0; i < 6; i++) {
        if (i >= 4 && w == 4592u && h == 3448u) { og_put(FH_ADDR[i], FH_ORIG[i], 4); continue; }   /* stock full request */
        enc_movw(b, FH_RD[i], v[i]); og_put(FH_ADDR[i], b, 4);
    }
}
static void restore_all(void)
{
    for (u32 i = 0; i < NA(GH); i++) og_put(GH[i].addr, GH[i].orig, 4);
    for (u32 i = 0; i < NA(GC); i++) og_put(GC[i].addr, GC[i].orig, GC[i].n);
    for (u32 i = 0; i < NA(G23); i++) og_put(G23[i].addr, G23[i].orig, G23[i].n);
    for (u32 i = 0; i < 6; i++) og_put(FH_ADDR[i], FH_ORIG[i], 4);
    c24_fw_raw(0, 0);
    applied = 0; kind = 0; og169_video = 1;
}
static int drive_4kphoto(void) { return (p_peek32(0x01f600c8 + 0x170) & (1u << 25)) || p_call(0x002b19bcu | 1, 0, 0, 0, 0) == 1; }
static int og_43_active(void)
{
    return applied && !drive_4kphoto() && !p_peek8(0x020709b8u + 0x120u)
        && p_peek8(0x01f600c8u + 0x15cu) == 5 && (p_peek8(0x01f600c8u + 0x1dbu) & 0x7fu) == 0x28u;
}
int og_43_active_v13(void)   /* light check for the display-size tramp: same state test, no p_call (task-safe) */
{
    return applied && !p_peek8(0x020709b8u + 0x120u)
        && p_peek8(0x01f600c8u + 0x15cu) == 5 && (p_peek8(0x01f600c8u + 0x1dbu) & 0x7fu) == 0x28u;
}
void og_disp_height_tramp(void);
void og_disp_tramp(void);
static u32 og_rec_aspect_hook(u32 standby_asp)
{
    (void)standby_asp;
    if (applied && kind == 8 && og_video_dial()) return 0x315u;   /* 16:9 full width: standby and recording */
    if (applied && !p_recording() && !p_peek8(0x020709b8u + 0x120u) && p_peek8(0x01f600c8u + 0x15cu) == 5
        && (p_peek8(0x01f600c8u + 0x1dbu) & 0x7fu) == 0x28u && p_peek8(0x02070870u + 0x12cu) == 0)
        return 0x123u;   /* standby only, never during record: 4:3 aspect */
    return ((u32 (*)(void))(0x0028124au | 1u))() ? 0x123u : 0x315u;
}
static u32 og_standby_aspect_hook(void) { return og_43_active() ? 0x100u : 0x500u; }
void og_disp_fix(u32 *res, u32 *asp)
{
    if (res[0] == 3840u && kind != 8 && og_43_active()) { res[0] = 3328u; res[1] = 2496u; asp[0] = 4u; asp[1] = 3u; }
}

/* Which still Aspect Ratio this build's open gate needs: 0x100 = 4:3 (the kind-6 line, 4128x3096), 0 = none. The 16:9
 * kind never reads the still aspect - it writes its own sensor window and request and keeps the camera's 4K 24p capture
 * key - so asking for Aspect Ratio 16:9 (as the full-width path of c24_set does) is not needed here. */
u32 og_aspect_want(void) { return og24_allow >= 8 ? 0u : 0x100u; }
int og_is169(void) { return applied && kind == 8; }
int og_kind_get(void) { return kind; }   /* feat.c compares it with og24_allow to notice a 4:3 <-> 16:9 switch */
int og_disp_kind169(void)   /* light check for the display-size tramp: same limiting state test, no p_call */
{
    return applied && kind == 8 && og_video_dial() && !p_peek8(0x020709b8u + 0x120u)
        && p_peek8(0x01f600c8u + 0x15cu) == 5 && (p_peek8(0x01f600c8u + 0x1dbu) & 0x7fu) == 0x28u;
}

int og_state(void) { return applied ? OG_43 : OG_OFF; }
int og_is24(void) { return applied; }
int og_is24c(void) { return applied && (kind == 4 || kind == 6); }      /* 24.00p files (need the playback fix) */
int og_is24c23(void) { return applied && (kind == 5 || kind == 7); }
int og_fh_active(void) { return applied && kind >= 6; }

/* mode: OG_OFF restores. Returns 0 ok, <0 refused (nothing written). */
int og_set(int mode)
{
    if (mode == OG_OFF) { if (!applied) return 0; if (p_recording()) return -2; restore_all(); return 0; }
    if (applied) return 0;
    if (p_recording()) return -2;
    if (p_peek8(0x01f600c8 + 0x15c) != 5) return -3;                       /* Rec Format MP4 */
    if (drive_4kphoto()) return -4;                                          /* case 5 belongs to 4K Photo then */
    if (og_aspect_want() && (p_peek16(0x01f5d0c8 + 0x34e) & 0xf00u) != og_aspect_want()) return -6;   /* v10: 0 = any aspect */
    if (p_peek8(0x01f600c8 + 0x1db) != 0x28) return -7;                     /* Rec Quality 4K 24p */
    if (c24_state_get()) return -9;
    u32 k = og24_allow;
    if (k < 4 || k > 8) return -10;
    if (k == 8) { if (!og169_ok()) return -11; } else if (k >= 6 && !fh_ok()) return -11;
    for (u32 i = 0; i < NA(GH); i++) if (!og_match(GH[i].addr, GH[i].orig, 4)) return -1;
    for (u32 i = 0; i < NA(GC); i++) if (!og_match(GC[i].addr, GC[i].orig, GC[i].n)) return -1;
    for (u32 i = 0; i < NA(G23); i++) if (!og_match(G23[i].addr, G23[i].orig, G23[i].n)) return -1;
    for (u32 i = 0; i < 6; i++) if (!og_match(FH_ADDR[i], FH_ORIG[i], 4)) return -1;
    kind = (int)k;
    c24_full = k == 8 ? 2 : k >= 6 ? 1 : 0;   /* 8: sensor mode 1 but the stock-height sub-table (no GUESSed heights) */
    int r = c24_fw_raw(1, k == 4 || k == 6);   /* v7: kind 8 keeps the camera's 23.98p record, no 24.000 relabel */
    c24_full = 0;
    if (r < 0) { kind = 0; return r == -9 ? -9 : -1; }
    if (k == 5 || k == 7) for (u32 i = 0; i < NA(G23); i++) og_put(G23[i].addr, G23[i].val, G23[i].n);
    /* v7: kind 8 writes NO GC entry at all. GC[0] swaps qid 0x28 onto key 0x94 (the firmware's 3328x2496 4:3 24.00p
     * key) and GC[1]/GC[2]/GC[3] belong to that key (4:3 movie aspect, 16:9->4:3 window index, AAC range). Leaving
     * the capture key at the camera's own 4K 24p key 0x79 is what makes the recorded file 3840x2160 16:9 - with GC[0]
     * in place the preview was wide but the file came out 4:3 (owner test, v6). */
    if (k != 8) for (u32 i = 0; i < NA(GC); i++) og_put(GC[i].addr, GC[i].val, GC[i].n);
    if (k >= 6) fh_write();
    applied = 1;
    {
        u32 targets[2] = { (u32)&og_rec_aspect_hook, (u32)&og_disp_height_tramp };
                int links[2] = { 0, 0 };
        u8 b[4];
        for (u32 i = 0; i < NA(GH); i++) { enc_bw(b, GH[i].addr, targets[i], links[i]); og_put(GH[i].addr, b, 4); }
    }
    return 0;
}
/* v13: feat.c calls this from the slow loop. In a stills dial the sensor window goes back to the camera's own bytes
 * (so every stills live view - P, M, A, whatever - is the stock path, no stretch); back in Creative Video it is written
 * from our variables again. */
void og_refresh(int re_qid);
void og_dial_changed(int dm)
{
    (void)dm;
    if (!applied || kind != 8 || p_recording()) return;
    int v = og_video_dial();
    if (v == og169_video) return;
    og169_video = v;
    if (v) { fh_write(); og_refresh(0); }
    else { for (u32 i = 0; i < 6; i++) og_put(FH_ADDR[i], FH_ORIG[i], 4); og_refresh(0); }
}
/* re-write the sensor/window instructions from the variables (Ultraviolet toggle, USB tuning); not while recording */
void og_uv_changed(void) { if (applied && kind >= 6 && !p_recording() && (kind == 8 ? (og169_video && og169_ok()) : fh_ok())) fh_write(); }
/* slow loop: never leave case 5 patched in stock 4K Photo */
int og_fh_poll(void) { if (applied && !p_recording() && drive_4kphoto()) { restore_all(); return 1; } return 0; }
int og_drive_4kphoto(void) { return drive_4kphoto(); }

/* Refresh movie aspect ([S2+0x64c]/[+0x67c]/[+0x6c6]), LV/capture state, and UI pipeline
 * on the firmware's UI task so Open Gate takes effect in place without manual dial cycling. */
static int og_refresh_job(u32 re_qid, u32 a1, u32 a2, u32 a3)
{
    (void)a1; (void)a2; (void)a3;
    if (p_recording()) return -1;
    if (re_qid && p_peek8(0x01f600c8u + 0x15c) == 5 && p_peek8(0x01f600c8u + 0x1db) == 0x28u
        && p_peek32(0x0036c134u) == 0x41f0e92du)
        ((void (*)(u32))(0x0036c134u | 1u))(0x28u);
    if (p_peek32(0x0036bd3eu) == 0x47f0e92du)
        ((void (*)(u32))(0x0036bd3eu | 1u))(0x01f556e8u);
    if (p_peek32(0x002bd114u) == 0xb5102000u)
        ((void (*)(void))(0x002bd114u | 1u))();
    return 0;
}
void og_refresh(int re_qid)
{
    if (!p_recording()) p_ui_call((u32)&og_refresh_job | 1u, re_qid ? 1u : 0u, 0, 0, 0);
}
