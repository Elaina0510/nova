/* NOVA display ownership (night 4). See disp.h and map/display-ownership.md. GX80 firmware v1.2 only.
 * Freestanding C, Thumb-2, no unaligned accesses, small stacks in the hook paths (GUI task 163 has 5 KiB). */
#include "disp.h"
#include "hud.h"
#include "gx80.h"

#define DMB() __asm volatile("dmb ish" ::: "memory")
#define DSB() __asm volatile("dsb sy" ::: "memory")

/* ---------------- firmware facts (v1.2) ---------------- */
#define SWAP_SITE   0x964408u      /* pb1: ldr r2,[pc,#0x100] (=0x3c05bf0); push {r4,r5,r6,lr}  -- swap funnel */
#define SWAP_CONT   0x96440du      /* continue at 0x96440c (subs r2,#0x14 ...) */
#define SWAP_LIT    0x03c05bf0u    /* the literal the displaced ldr loads */
static const u8 SWAP_ORIG[4] = { 0x40, 0x4a, 0x70, 0xb5 };
#define VIS_SITE    0x2b583cu      /* program, in 0x2b57ba: bl 0x1b83a2 (apply plane enables to the display block) */
static const u8 VIS_ORIG[4]  = { 0x02, 0xf7, 0xb1, 0xfd };
#define VIS_APPLY   0x1b83a3u
#define SRC_SITE0   0x970f78u      /* pb1, in 0x970f14 (display-mode setup): bl 0xd027a */
#define SRC_SITE1   0x97249cu      /* pb1, in 0x97239c (re-point after a display change): bl 0xd027a */
static const u8 SRC_ORIG0[4] = { 0x5f, 0xf7, 0x7f, 0xd9 };
static const u8 SRC_ORIG1[4] = { 0x5d, 0xf7, 0xed, 0xde };
#define SET_SRC     0xd027bu       /* AVIO_PLANE_SetGfxDisplaySource(struct *, cb) */
#define LOCK13_ACQ  0x2b5781u      /* spinlock 0x13 (IRQs off) taken around every visibility change */
#define LOCK13_REL  0x2b5b21u
#define VIS_REAPPLY 0x2b57bbu      /* 0x2b57ba(out, x, 1): re-apply the firmware's cached combined mask [0x1d761d8+out] */
#define VIS_DMODE   0x01d761dcu    /* u32 per output: UI-plane mode the applier puts into the enable record when bit 3 is set */
#define EGL_WAIT_CLIENT 0x98b31fu
#define DC_CLEAN_INV ((void (*)(void *, u32))0x434028)
#define OSD0        0x0564cd00u
#define OSD1        0x059d0d00u
#define OSD_STRIDE  5120u
#define SCR_LCD     0x03dc3058u    /* screen entries: +0x2c -> surface record {+4 EGLSurface, +0xe idx, +0x10, +0x14} */
#define SCR_TV      0x03dc3090u
#define TVSCREEN    0x03c0543cu    /* s32: -1 = no TV/HDMI */
#define SHADOW_D    0x01d93640u    /* register shadow, LCD block +0x120: UI-plane source address (bus handle) */
#define UI_APP      0x01d6dbd4u

/* ---------------- state ---------------- */
/* readable over USB by symbol (live tools / map/display-ownership.md §6): disp_st (counters), disp_state_v, disp_F */
disp_stats disp_st;
volatile u32 disp_state_v;                 /* DISP_* */
volatile u32 disp_F;                       /* NOVA's scan-out buffer while owned */
#define DS disp_st
#define state disp_state_v
#define F disp_F
static int installed;
static volatile u32 rel_req, rel_app0, rel_t0;
static volatile u32 hb;                    /* NOVA heartbeat (ms) */
static volatile u32 dead;                  /* key-task watchdog says NOVA's task is gone */
static volatile u32 gui_in;                /* the GUI task is inside the swap funnel */
volatile u32 disp_sync_on = 1;
volatile u32 disp_release_wait_ms = 34;   /* hand-back: sleep before reusing F (2 refreshes: the new address latches at a vsync) */

/* ---------------- tramps ---------------- */
/* Swap funnel: entered by b.w from 0x964408 (r0 = EGLSurface, r1 = int *idx_out), GUI task. 0x972e5a pushed
 * {r3,r4,r5,lr} right before calling 0x964408, so at entry [sp+12] = return address into 0x972e5a's caller. */
__asm__(
    "  .syntax unified\n  .thumb\n  .text\n"
    "  .global disp_swap_tramp\n  .type disp_swap_tramp, %function\n  .thumb_func\n"
    "disp_swap_tramp:\n"
    "  push {r4, r5, r6, lr}\n"
    "  mov r4, r0\n  mov r5, r1\n"
    "  ldr r2, [sp, #28]\n"           /* 16 (our push) + 12 */
    "  bl disp_swap_pre\n"
    "  cbz r0, 1f\n"
    "  mov r0, r4\n  mov r1, r5\n"
    "  bl disp_swap_orig\n"
    "  mov r6, r0\n"
    "  mov r0, r4\n  mov r1, r5\n  ldr r2, [sp, #28]\n"
    "  bl disp_swap_post\n"
    "  mov r0, r6\n"
    "  pop {r4, r5, r6, pc}\n"
    "1: movs r0, #1\n"                /* suppressed: the original always returns 1; *idx_out was written by disp_swap_pre */
    "  pop {r4, r5, r6, pc}\n"
    "  .thumb_func\n"
    "disp_swap_orig:\n"               /* the displaced instructions, then the rest of 0x964408 (returns with pop {..,pc}) */
    "  ldr r2, 2f\n"
    "  push {r4, r5, r6, lr}\n"
    "  ldr r12, 3f\n"
    "  bx r12\n"
    "  .align 2\n"
    "2: .word 0x03c05bf0\n"
    "3: .word 0x0096440d\n"
    /* source-write shims: replace 'bl 0xd027a' at 0x970f78 / 0x97249c; r0 = struct, r1 = cb */
    "  .global disp_src_tramp0\n  .thumb_func\n"
    "disp_src_tramp0:\n  movs r2, #0\n  b.w disp_setsrc\n"
    "  .global disp_src_tramp1\n  .thumb_func\n"
    "disp_src_tramp1:\n  movs r2, #1\n  b.w disp_setsrc\n"
    "  .ltorg\n");
extern void disp_swap_tramp(void), disp_src_tramp0(void), disp_src_tramp1(void);

/* ---------------- helpers ---------------- */
static int enc_b(u32 at, u32 to, int link, u8 out[4])     /* Thumb-2 b.w (link 0) / bl (link 1) */
{
    int off = (int)((to & ~1u) - (at + 4));
    if (off < -0x1000000 || off > 0xfffffe) return -1;
    u32 o = (u32)off, s = (o >> 24) & 1, i1 = (o >> 23) & 1, i2 = (o >> 22) & 1;
    u16 h1 = (u16)(0xf000 | (s << 10) | ((o >> 12) & 0x3ff));
    u16 h2 = (u16)((link ? 0xd000 : 0x9000) | (((~(i1 ^ s)) & 1) << 13) | (((~(i2 ^ s)) & 1) << 11) | ((o >> 1) & 0x7ff));
    out[0] = (u8)h1; out[1] = (u8)(h1 >> 8); out[2] = (u8)h2; out[3] = (u8)(h2 >> 8);
    return 0;
}
static int same4(u32 a, const u8 *b) { for (int i = 0; i < 4; i++) if (p_peek8(a + (u32)i) != b[i]) return 0; return 1; }
static u32 rec_of(u32 scr)
{
    u32 s = p_peek32(scr + 0x2c);
    if (s < 0x03c00000u || s >= 0x03e14000u || (s & 3)) return 0;
    u32 a = p_peek32(s + 0x10) & ~0x10000000u, b = p_peek32(s + 0x14) & ~0x10000000u;
    if (!((a == OSD0 && b == OSD1) || (a == OSD1 && b == OSD0))) return 0;
    return s;
}
static u32 front_of(u32 rec, u32 idx) { return (idx == 1 ? p_peek32(rec + 0x10) : p_peek32(rec + 0x14)) & ~0x10000000u; }   /* 0x972e30 */
static u32 back_of(u32 rec, u32 idx)  { return (idx == 1 ? p_peek32(rec + 0x14) : p_peek32(rec + 0x10)) & ~0x10000000u; }
static u32 lcd_front(void) { u32 r = rec_of(SCR_LCD); return r ? front_of(r, p_peek16(r + 0xe)) : 0; }
static int tv_on(void) { return (int)p_peek32(TVSCREEN) != -1; }
static int site_of(u32 lr)
{
    switch (lr & ~1u) {
    case 0x9721dc: return DSC_BEGIN_LCD;   case 0x9721f0: return DSC_BEGIN_TV;
    case 0x972532: return DSC_PRESENT_LCD; case 0x972546: return DSC_PRESENT_TV;
    case 0x97264e: return DSC_RESYNC_LCD;  case 0x97269a: return DSC_RESYNC_TV;
    }
    return DSC_OTHER;
}
static void viol(volatile u32 *which) { (*which)++; DS.violations++; }
/* re-apply the firmware's own cached visibility (lock 0x13 as 0x2b592a does); our applier hook decides what reaches hw */
static void vis_reapply(int out)
{
    u32 ctx = 0;
    ((void (*)(u32, u32 *))LOCK13_ACQ)(0x13, &ctx);
    ((void (*)(u32, u32, u32))VIS_REAPPLY)((u32)out, 0, 1);
    ((void (*)(u32, u32 *))LOCK13_REL)(0x13, &ctx);
    DS.vis_reapplies++;
}
static void vis_reapply_all(void) { vis_reapply(0); if (tv_on()) vis_reapply(1); }
/* masking lasts until the actual hand-back swap, also when NOVA's task is dead (else plane A would reappear over NOVA's
 * frozen frame before the firmware's next present: found by the long emulation run) */
static int policy_active(void) { return state == DISP_OWN || state == DISP_FREEZING; }
/* copy the visible part of buffer src over buffer dst (GUI task, GPU idle; or task fallback) */
static void buf_copy(u32 dst, u32 src)
{
    int rows = tv_on() ? 720 : SCR_H, words = tv_on() ? 1280 : SCR_W;
    for (int y = 0; y < rows; y++) {
        const u32 *s = (const u32 *)(src + (u32)y * OSD_STRIDE); u32 *d = (u32 *)(dst + (u32)y * OSD_STRIDE);
        DC_CLEAN_INV((void *)s, (u32)words * 4);                         /* the GPU wrote src: no stale CPU lines */
        for (int x = 0; x < words; x += 4) { u32 a = s[x], b = s[x + 1], c = s[x + 2], e = s[x + 3]; d[x] = a; d[x + 1] = b; d[x + 2] = c; d[x + 3] = e; }
        dcache_clean(d, (u32)words * 4);
    }
    DSB();
}

/* ---------------- the swap funnel (GUI task) ---------------- */
int disp_swap_pre(u32 eglsurf, u32 *idxp, u32 caller)
{
    gui_in = 1; DMB();
    int si = site_of(caller); DS.calls[si]++;
    u32 rl = rec_of(SCR_LCD), rt = p_peek32(SCR_TV + 0x2c);
    int lcd = rl && p_peek32(rl + 4) == eglsurf;
    int tv = !lcd && rt && (rt & 3) == 0 && rt >= 0x03c00000u && rt < 0x03e14000u && p_peek32(rt + 4) == eglsurf;
    u32 now = p_ticks();
    if (state != DISP_STOCK) {
        u32 age = now - hb; if (age > DS.hb_age_max) DS.hb_age_max = age;
        if ((dead || age > DISP_DEAD_MS) && rel_req != DISP_REL_DEAD) { rel_req = DISP_REL_DEAD; rel_t0 = now; DS.dead_releases++; }
        if (state == DISP_OWN && rl && lcd) { u32 sh = p_peek32(SHADOW_D) & ~0x10000000u; DS.shadow_checks++; DS.shadow_last = sh; if (sh != F) viol(&DS.v_shadow); }
        int go = 0;
        if (state == DISP_OWN && rel_req && lcd && (si == DSC_PRESENT_LCD || si == DSC_RESYNC_LCD || rel_req == DISP_REL_DEAD)) {
            if (rel_req == DISP_REL_HANDOVER) go = p_peek32(UI_APP) != rel_app0 || now - rel_t0 >= DISP_HANDOVER_ANY_MS;
            else go = 1;
        }
        if (!go) {                                                        /* frozen: no buffer exchange, index unchanged */
            u32 r = lcd ? rl : (tv ? rt : 0);
            if (!r) { u32 s = p_peek32(SCR_LCD + 0x2c); if (s >= 0x03c00000u && s < 0x03e14000u && !(s & 3) && p_peek32(s + 4) == eglsurf) r = s; }   /* review: never store a made-up index 0 */
            *idxp = r ? p_peek16(r + 0xe) : 0;
            if (disp_sync_on) ((u32 (*)(void))EGL_WAIT_CLIENT)();       /* flush the GPU queue as the swap would have */
            DS.suppressed[si]++;
            DMB(); gui_in = 0; DMB();
            return 0;
        }
        /* release at this swap: the firmware's back buffer holds the complete frame it wants to show */
        if (disp_sync_on) ((u32 (*)(void))EGL_WAIT_CLIENT)();
        state = DISP_RELEASING; DMB();
    }
    hud_swap_begin(lcd && rl ? back_of(rl, p_peek16(rl + 0xe)) : 0);    /* HUD: compose into the buffer about to be shown */
    return 1;
}
void disp_swap_post(u32 eglsurf, u32 *idxp, u32 caller)
{
    int si = site_of(caller); DS.real[si]++;
    u32 rl = rec_of(SCR_LCD);
    int lcd = rl && p_peek32(rl + 4) == eglsurf;
    u32 nf = lcd ? front_of(rl, *idxp) : 0;                              /* 0x972e5a stores *idxp after we return */
    if (state == DISP_OWN) viol(&DS.v_swap);                              /* (FREEZING may legally start while a swap runs: the task waits for gui_in) */
    if (state == DISP_RELEASING) {
        /* the scan-out may stay on F until the next vsync latches the new address: writing F before that could show a
         * NOVA/firmware split for one refresh. Sleep (GUI task, UI lock held; only the GUI and the screenshot use it). */
        if (disp_release_wait_ms) dly_tsk(disp_release_wait_ms);
        u32 t0 = p_ticks();
        if (nf && nf != F) { buf_copy(F, nf); hud_buffer_copied(F, nf); }  /* F becomes the back buffer: give it the frame */
        DS.copy_us_last = (p_ticks() - t0) * 1000u;
        F = 0; rel_req = DISP_REL_NONE; DMB(); state = DISP_STOCK; DMB();
        vis_reapply_all();                                                /* the firmware's own mask, exactly */
        DS.releases++; { u32 d = p_ticks() - rel_t0; DS.release_ms_last = d; if (d > DS.release_ms_max) DS.release_ms_max = d; }
    }
    /* review: 0x972e5a stores the new index (strh at 0x972e70) only AFTER we return; store the same value now, before
     * gui_in drops, so disp_own()/hud task_write never read the pre-swap index (F would be the new GPU back buffer) */
    if (lcd && (si == DSC_BEGIN_LCD || si == DSC_PRESENT_LCD || si == DSC_RESYNC_LCD || ((si == DSC_BEGIN_TV || si == DSC_PRESENT_TV || si == DSC_RESYNC_TV) && p_peek32(SCR_TV + 0x2c) == rl)))
        *(volatile u16 *)(rl + 0xe) = (u16)*idxp;
    hud_swap_end(nf);
    DMB(); gui_in = 0; DMB();
}

/* ---------------- visibility applier hook (any task, lock 0x13 held, IRQs off) ----------------
 * v = record built by 0x2b57ba: [0] out, [1] master (bit 7), [2] PIC1, [3] PIC2, [4] A, [5] B, [6] C, [7] UI-plane mode
 * (bit 3), [8] UI plane on output 1 (alternate), [9], [10]. */
u32 disp_vis_hook(u32 *v)
{
    DS.vis_applies++;
    if ((policy_active() || state == DISP_RELEASING) && v[0] <= 1) {     /* review: RELEASING too (set before the hand-back swap; STOCK + reapply restore) */
        DS.vis_owned++;
        if (v[1]) {                                                       /* output on: only the UI plane (and the picture) */
            u32 ch = v[4] | v[5] | v[6];
            v[4] = 0; v[5] = 0; v[6] = 0;
            if (v[0] == 0 && !v[7] && !v[8]) { u32 m = p_peek32(VIS_DMODE); if (m) { v[7] = m; ch = 1; } }
            if (ch) DS.vis_masked++;
            if (v[4] | v[5] | v[6]) viol(&DS.v_layer);
            if (v[0] == 0 && !v[7] && !v[8]) viol(&DS.v_layer);           /* UI plane would stay off (mode unknown) */
        }
    }
    return ((u32 (*)(u32 *))VIS_APPLY)(v);
}
/* ---------------- plane-D source writes (GUI task) ---------------- */
int disp_setsrc(u32 *s, u32 cb, u32 site)
{
    site &= 1; DS.src_writes[site]++;
    if (policy_active() && F && s[0] <= 1 && s[1] == 6) {
        u32 a = s[2] & ~0x10000000u;
        if ((a == OSD0 || a == OSD1) && a != F) { s[2] = F | (s[2] & 0x10000000u); DS.src_pinned[site]++; }
        if ((s[2] & ~0x10000000u) != F) viol(&DS.v_srcpin);
    }
    return ((int (*)(u32 *, u32))SET_SRC)(s, cb);
}

/* ---------------- NOVA task side ---------------- */
static void wait_gui(void)
{
    u32 t0 = p_ticks();
    for (int i = 0; i < 300 && gui_in; i++) dly_tsk(1);
    u32 d = p_ticks() - t0; if (d > DS.gui_wait_ms_max) DS.gui_wait_ms_max = d;
}
void disp_alive(void) { hb = p_ticks(); }
int disp_own(void)
{
    if (!installed) return 0;
    hb = p_ticks(); dead = 0;
    if (state == DISP_OWN) {
        if (rel_req) { rel_req = DISP_REL_NONE; DMB(); wait_gui(); DS.cancels++; }   /* re-opened before the hand-back happened */
        if (state == DISP_OWN) return 1;
    }
    if (state == DISP_RELEASING) { wait_gui(); }                          /* the GUI task is finishing a hand-back */
    if (state != DISP_STOCK) return 0;
    state = DISP_FREEZING; DMB();                                         /* from now on no swap starts */
    wait_gui();                                                           /* ... and none is running (Dekker: gui_in raised before state is read) */
    if (gui_in) { state = DISP_STOCK; DMB(); DS.open_aborts++; return 0; }
    u32 f = lcd_front();
    if (!f) { state = DISP_STOCK; DMB(); DS.open_aborts++; return 0; }
    u32 sh = p_peek32(SHADOW_D) & ~0x10000000u;
    if (sh != f) DS.open_mismatch++;                                      /* model violated: diagnostics (hardware check H1) */
    F = f; DS.front = f; hud_buffer_lost(f);
    state = DISP_OWN; DMB();
    vis_reapply_all();                                                    /* planes A/B/C off, UI plane on, before NOVA draws */
    DS.owns++;
    return 1;
}
void disp_release(int kind, int app0)
{
    if (state != DISP_OWN || rel_req) return;
    rel_app0 = (u32)app0; rel_t0 = p_ticks(); DMB(); rel_req = (u32)kind; DMB();
}
void disp_poll(u32 now)
{
    hb = now;
    if (state == DISP_OWN) {
        u32 sh = p_peek32(SHADOW_D) & ~0x10000000u; DS.shadow_checks++; DS.shadow_last = sh;
        if (sh != F) viol(&DS.v_shadow);
        if (rel_req && now - rel_t0 >= DISP_REL_TIMEOUT_MS) {            /* the GUI task presented nothing: hand back from here */
            state = DISP_RELEASING; DMB(); wait_gui();
            u32 f = F;
            /* no GPU sync from this task: clear our pixels (transparent) instead of copying a frame that may be half drawn */
            /* f == 0: a present arrived just as the timeout ran out and the GUI task finished the release while we waited
             * for it (disp_swap_post: F = 0). Nothing of ours is left on screen then; clearing "the buffer at 0" would zero
             * 480 rows from address 0 upwards, through the firmware's code. Same guard as disp_reset. */
            if (f) {
                for (int y = 0; y < SCR_H; y++) { p_memset((void *)(f + (u32)y * OSD_STRIDE), 0, SCR_W * 4); dcache_clean((void *)(f + (u32)y * OSD_STRIDE), SCR_W * 4); }
                hud_buffer_lost(f);
                DS.release_timeouts++; DS.releases++;
            }
            F = 0; rel_req = DISP_REL_NONE; DMB(); state = DISP_STOCK; DMB();
            vis_reapply_all();
        }
    }
}
int disp_owned(void) { return state == DISP_OWN || state == DISP_FREEZING; }
int disp_state(void) { return (int)state; }
u32 disp_front(void) { return state == DISP_OWN ? F : 0; }
void disp_task_dead(void) { if (state != DISP_STOCK) dead = 1; }
void disp_reset(void)
{
    dead = 0;
    if (state == DISP_STOCK) return;
    state = DISP_RELEASING; DMB(); wait_gui();
    u32 f = F;
    if (f && lcd_front() == f)                                            /* still the same surface: remove NOVA's frame (transparent) */
        for (int y = 0; y < SCR_H; y++) { p_memset((void *)(f + (u32)y * OSD_STRIDE), 0, SCR_W * 4); dcache_clean((void *)(f + (u32)y * OSD_STRIDE), SCR_W * 4); }
    F = 0; rel_req = DISP_REL_NONE; DMB(); state = DISP_STOCK; DMB();
    if (installed) vis_reapply_all();
}
const disp_stats *disp_get_stats(void) { DS.magic = 0x50534944u; DS.state_copy = state; DS.rel_req = rel_req; DS.installed = (u32)installed; return &DS; }
int disp_installed(void) { return installed; }

int disp_install(void)
{
    if (installed) return 1;
    u8 b0[4], b1[4], b2[4], b3[4];
    if (enc_b(SWAP_SITE, (u32)&disp_swap_tramp, 0, b0) || enc_b(VIS_SITE, (u32)&disp_vis_hook, 1, b1) ||
        enc_b(SRC_SITE0, (u32)&disp_src_tramp0, 1, b2) || enc_b(SRC_SITE1, (u32)&disp_src_tramp1, 1, b3)) return -7;
    /* each site must hold the original bytes, or exactly our own patch (warm restart that kept part of the image) */
    if (!(same4(SWAP_SITE, SWAP_ORIG) || same4(SWAP_SITE, b0)) || p_peek32(SWAP_SITE + 0x104) != SWAP_LIT) return -1;  /* ldr r2,[pc,#0x100] -> 0x96450c */
    if (!(same4(VIS_SITE, VIS_ORIG) || same4(VIS_SITE, b1))) return -2;
    if (!(same4(SRC_SITE0, SRC_ORIG0) || same4(SRC_SITE0, b2)) || !(same4(SRC_SITE1, SRC_ORIG1) || same4(SRC_SITE1, b3))) return -3;
    if (p_peek16(0x972e68) != 0xf7f1 || p_peek16(0x972e6a) != 0xface || p_peek16(0x972e5a) != 0xb538) return -4;   /* bl 0x964408; push {r3,r4,r5,lr} */
    if ((p_peek32(0x98b31e) & 0xffff) != 0xb570) return -5;                                    /* eglWaitClient */
    if (!rec_of(SCR_LCD)) return -6;
    state = DISP_STOCK; rel_req = 0; F = 0; dead = 0; DS.magic = 0x50534944u;
    installed = 1; DMB();
    p_code_patch(VIS_SITE, b1, 4);                                        /* pass-through while STOCK */
    p_code_patch(SRC_SITE0, b2, 4); p_code_patch(SRC_SITE1, b3, 4);
    p_code_patch(SWAP_SITE, b0, 4);                                       /* each: one aligned word, one cache line */
    return 1;
}
void disp_remove(void)
{
    if (!installed || state != DISP_STOCK) return;
    p_code_patch(SWAP_SITE, SWAP_ORIG, 4);
    p_code_patch(SRC_SITE1, SRC_ORIG1, 4); p_code_patch(SRC_SITE0, SRC_ORIG0, 4);
    p_code_patch(VIS_SITE, VIS_ORIG, 4);
    installed = 0;
}
void disp_recheck(void)
{
    if (!installed) return;
    if (same4(SWAP_SITE, SWAP_ORIG)) { installed = 0; state = DISP_STOCK; rel_req = 0; F = 0; }   /* image restored: stock */
}
