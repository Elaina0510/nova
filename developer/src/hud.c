/* NOVA HUD: native-like live-view overlay elements (GX80 firmware v1.2 only). See hud.h and map/native-overlays.md.
 * Freestanding C, Thumb-2, no libc, no unaligned accesses. Uses plat.h (p_peek*, p_code_patch, p_ticks) and the
 * loader SDK (gx80.h: irq_lock/irq_restore, dcache_clean). Pass dayHUD, 19 Nov 2026. */
#include "hud.h"
#include "disp.h"
#include "gx80.h"

#define DMB() __asm volatile("dmb ish" ::: "memory")
#define DSB() __asm volatile("dsb sy" ::: "memory")

/* ---------------- firmware facts (v1.2), evidence in map/native-overlays.md ---------------- */
/* night 4: the compositing point moved from the present 0x966d08 to the swap funnel 0x964408 (disp.c): every buffer
 * exchange of the UI surface, including the frame-begin swap 0x973d88 -> 0x966cf0 -> 0x9720e4 that never passed 0x966d08,
 * now carries the HUD composition. */
#define OSD0        0x0564cd00u
#define OSD1        0x059d0d00u
#define OSD_STRIDE  5120u          /* bytes (1280 px) */
#define SCRTAB      0x03dc3058u    /* LCD screen entry; +0x2c -> screen-surface record */
#define SHADOW_D    0x01d93640u    /* register shadow: UI-plane source address (bus handle) */
#define TVSCREEN    0x03c0543cu    /* s32 [0x3c05420+0x1c]: -1 = no TV/HDMI output */
#define UI_APP      0x01d6dbd4u    /* u32 current app id, 1 = shooting screen */
#define UI_SCREEN   0x01d6dba0u    /* u16 screen id, 0x1001 = rec live view */
#define UI_MSG      0x01d6dbaau    /* u16 current firmware message number, 0 = none */
#define EGL_WAIT_CLIENT 0x98b31fu  /* eglWaitClient(void): EGL sync point for the current (GUI-thread) context */
#define DC_CLEAN_INV ((void (*)(void *, u32))0x434028)   /* ARM: DCCIMVAC loop, 64-byte lines, IRQ-masked */
#define TOUCH_REC   0x03e035f0u    /* 22 hit-region records, stride 0x254 (pb1 0xa535f4) */
#define TOUCH_N     22
#define D_BASE      0x03dfce90u    /* pb1 drawing mirror (header + S2 copy) */
#define DISP_MODE   (0x01f600c8u + 0x197)   /* S+0x197 DISP. mode */

/* ---------------- state ---------------- */
static hud_elem E[HUD_MAX];
static int n_elem, installed;
static volatile u32 hlock;                /* compositor lock (LDREX/STREX): held by the GUI task across a whole swap */
static volatile u32 swaps;                /* incremented by the GUI task before it composes into a back buffer */
static volatile u32 hook_busy;
static int sync_on = 1;
static hud_stats ST;
static int cur_style = -1;
static volatile u32 suspended;            /* hud_suspend: NOVA's task is gone / NOVA stays out of the way */
static int gui_got;                       /* the GUI task holds hlock between hud_swap_begin and hud_swap_end */

/* ---------------- helpers ---------------- */
static int lock_try(void)
{
    u32 old, fail = 1;
    __asm volatile("ldrex %0, [%1]" : "=&r"(old) : "r"(&hlock) : "memory");
    if (old == 0) __asm volatile("strex %0, %2, [%1]" : "=&r"(fail) : "r"(&hlock), "r"(1u) : "memory");
    else __asm volatile("clrex" ::: "memory");
    if (fail) return 0;
    DMB(); return 1;
}
static void lock_rel(void) { DMB(); hlock = 0; DMB(); }

/* screen-surface record (pb1 0x963f3c): +0xe u16 index, +0x10/+0x14 buffer handles; displayed = 0x972e30 rule */
static u32 surf_rec(void)
{
    u32 s = p_peek32(SCRTAB + 0x2c);
    if (s < 0x03c00000u || s >= 0x03e14000u || (s & 3)) return 0;
    u32 a = p_peek32(s + 0x10) & ~0x10000000u, b = p_peek32(s + 0x14) & ~0x10000000u;
    if (!((a == OSD0 && b == OSD1) || (a == OSD1 && b == OSD0))) return 0;
    return s;
}
static u32 osd_front(void) { u32 s = surf_rec(); if (!s) return 0; return (p_peek16(s + 0xe) == 1 ? p_peek32(s + 0x10) : p_peek32(s + 0x14)) & ~0x10000000u; }
static u32 osd_back(void)  { u32 s = surf_rec(); if (!s) return 0; return (p_peek16(s + 0xe) == 1 ? p_peek32(s + 0x14) : p_peek32(s + 0x10)) & ~0x10000000u; }
static int bufidx(u32 fb) { return fb == OSD1; }

#define HASH0 0x811c9dc5u
/* hash + 'all transparent' test of a rect in an OSD buffer (cache lines cleaned+invalidated first) */
static u32 rect_hash(u32 fb, int x, int y, int w, int h, int *zero)
{
    u32 hsh = HASH0, any = 0;
    for (int r = 0; r < h; r++) {
        u32 *p = (u32 *)(fb + (u32)(y + r) * OSD_STRIDE + (u32)x * 4);
        DC_CLEAN_INV(p, (u32)w * 4);
        for (int i = 0; i < w; i++) { u32 v = p[i]; any |= v; hsh = (hsh ^ v) * 0x01000193u; }
    }
    *zero = any == 0; return hsh;
}
/* copy rows r0..r1 of a sprite (NULL = transparent) into the rect; returns the running hash of the words actually
 * written (same order as rect_hash), and ORs them into *any, so a torn one-buffer sprite still hashes correctly */
static u32 rows_write(u32 fb, int x, int y, int w, int r0, int r1, const u32 *src, u32 hsh, u32 *any, u32 solid)
{
    u32 a = 0;
    for (int r = r0; r < r1; r++) {
        u32 *d = (u32 *)(fb + (u32)(y + r) * OSD_STRIDE + (u32)x * 4);
        if (src) { const u32 *s = src + r * w; for (int i = 0; i < w; i++) { u32 v = s[i]; d[i] = v; a |= v; hsh = (hsh ^ v) * 0x01000193u; } }
        else if (solid) { for (int i = 0; i < w; i++) { d[i] = solid; hsh = (hsh ^ solid) * 0x01000193u; } a |= solid; }   /* build 2: solid element (no sprite memory) */
        else for (int i = 0; i < w; i++) d[i] = 0;
        dcache_clean(d, (u32)w * 4);
    }
    if (any) *any |= a;
    return hsh;
}

/* ---------------- visibility ---------------- */
static int hidden_reason_now(void)
{
    if (suspended) return HUD_HIDE_OFF;
    if (disp_owned()) return HUD_HIDE_MENU;                              /* NOVA's own menu owns the whole screen */
    if ((int)p_peek32(TVSCREEN) != -1) return HUD_HIDE_TV;             /* HDMI/TV: different raster, not handled */
    if (p_peek32(UI_APP) != 1) return HUD_HIDE_APP;                      /* menu, Q.MENU, playback, popups */
    u16 scr = p_peek16(UI_SCREEN);
    if (scr != 0x1001) return HUD_HIDE_SCREEN;
    if (p_peek8(D_BASE) || p_peek8(D_BASE + 1) || p_peek8(D_BASE + 2) || p_peek16(D_BASE + 4) || p_peek16(D_BASE + 6) != 0x1001)
        return HUD_HIDE_SCREEN;                                          /* pb1 'plain live view' gate (0x9db852, 0x9e3790): no overlay/popup */
    if (p_peek8(DISP_MODE) == 10) return HUD_HIDE_SCREEN;                /* monitor-info black screen */
    if (p_peek16(UI_MSG) != 0) return HUD_HIDE_MESSAGE;                  /* firmware message/toast up */
    if (!surf_rec()) return HUD_HIDE_NOSURF;
    return HUD_HIDE_NONE;
}
int hud_hidden_reason(void) { return hidden_reason_now(); }

/* ---------------- compositing one element into one buffer (caller holds the lock if needed) ---------------- */
enum { OWN_FREE = 0, OWN_OURS, OWN_NATIVE };
/* who owns rect (x,y,w,h) of buffer b now: transparent, ours (unchanged since we wrote it), or a native element */
static int owner(hud_elem *e, u32 fb, int b, int x, int y, int w, int h)
{
    int zero; u32 hs = rect_hash(fb, x, y, w, h, &zero);
    if (zero) return OWN_FREE;
    if (e->bunk[b] && e->bw[b] && e->bx[b] == x && e->by[b] == y && e->bw[b] == w && e->bh[b] == h) return OWN_OURS;
    if (e->bw[b] && e->bx[b] == x && e->by[b] == y && e->bw[b] == w && e->bh[b] == h && e->bhash[b] == hs) return OWN_OURS;
    return OWN_NATIVE;
}
/* erase what e left in buffer b, if it is still ours */
static void erase_in(hud_elem *e, u32 fb, int b)
{
    if (!e->bw[b]) return;
    if (owner(e, fb, b, e->bx[b], e->by[b], e->bw[b], e->bh[b]) == OWN_OURS) rows_write(fb, e->bx[b], e->by[b], e->bw[b], 0, e->bh[b], 0, 0, 0, 0);
    e->bw[b] = 0; e->bunk[b] = 0;
}
/* hook path: whole element in one go (GPU idle, buffer not displayed) */
static void compose_in(hud_elem *e, u32 fb, int b, u32 now)
{
    int show = e->want && e->placed && (int)(now - e->yield_until) >= 0;
    if (e->bw[b] && (!show || e->bx[b] != e->x || e->by[b] != e->y || e->bw[b] != e->w || e->bh[b] != e->h)) erase_in(e, fb, b);
    if (!show) return;
    int o = owner(e, fb, b, e->x, e->y, e->w, e->h);
    if (o == OWN_NATIVE) { e->yield_until = now + 250; e->n_yield++; ST.yields++; e->bw[b] = 0; return; }
    if (o == OWN_OURS && !e->bunk[b] && e->bw[b] == e->w && e->bh[b] == e->h
        && e->bx[b] == e->x && e->by[b] == e->y && e->bseq[b] == e->seq) return;   /* unchanged pixels already verified in buffer */
    u32 k = e->pub & 1; const u32 *s = e->spr[k];
    u32 sq = e->seq;
    u32 any = 0, hs = rows_write(fb, e->x, e->y, e->w, 0, e->h, e->solid ? 0 : s, HASH0, &any, e->solid);
    e->bx[b] = e->x; e->by[b] = e->y; e->bw[b] = e->w; e->bh[b] = e->h; e->bseq[b] = sq; e->bunk[b] = 0;
    e->bhash[b] = hs;
    if (!any) e->bw[b] = 0;                                              /* fully transparent sprite: nothing of ours there */
}

static int any_shown(int b)
{
    for (int i = 0; i < n_elem; i++) if (E[i].want || E[i].bw[b] || E[i].bw[b ^ 1]) return 1;
    return 0;
}
/* ---------------- swap-funnel hooks (GUI task, called by disp.c around EVERY real buffer exchange) ----------------
 * hud_swap_begin(back): back = the LCD buffer about to be shown (0 = TV surface or unknown: lock only). Takes the
 * compositor lock and keeps it until hud_swap_end, so NOVA's task never writes a buffer while it changes role. */
void hud_swap_begin(u32 fb)
{
    ST.presents++;
    gui_got = 0;
    if (!installed) return;
    for (u32 i = 0; i < 200000u && !(gui_got = lock_try()); i++) ;     /* the task holds it only with IRQs off, < 0.2 ms */
    if (!gui_got) ST.skipped_nolock++;
    hook_busy = 1; swaps++; DMB();
    if (!fb || (fb != OSD0 && fb != OSD1)) return;
    ST.swaps++;
    int b = bufidx(fb); ST.last_back = fb;
    if (!any_shown(b)) return;                                           /* nothing of ours: leave the frame alone, no GPU wait */
    u32 t0 = p_ticks();
    if (sync_on) ((u32 (*)(void))EGL_WAIT_CLIENT)();                     /* GPU has finished the back buffer */
    u32 ts = p_ticks() - t0; if (ts > ST.sync_ms_max) ST.sync_ms_max = ts;
    int hide = hidden_reason_now(); ST.hidden_reason = (u32)hide;
    u32 now = p_ticks();
    for (int i = 0; i < n_elem; i++) {
        hud_elem *e = &E[i];
        if (hide) { if (e->bw[b]) erase_in(e, fb, b); continue; }
        compose_in(e, fb, b, now);
    }
    DSB();
    if (hide) ST.skipped_hidden++; else ST.composed++;
    ST.hook_us_last = (p_ticks() - t0) * 1000u;
}
void hud_swap_end(u32 new_front)
{
    if (new_front) ST.last_front = new_front;
    hook_busy = 0; DMB();
    if (gui_got) { gui_got = 0; lock_rel(); }
}
/* disp.c copied buffer src over dst (GUI task, inside begin/end): dst now holds exactly what we wrote into src */
void hud_buffer_copied(u32 dst, u32 src)
{
    if ((dst != OSD0 && dst != OSD1) || (src != OSD0 && src != OSD1) || dst == src) return;
    int d = bufidx(dst), s2 = bufidx(src);
    for (int i = 0; i < n_elem; i++) { hud_elem *e = &E[i];
        e->bx[d] = e->bx[s2]; e->by[d] = e->by[s2]; e->bw[d] = e->bw[s2]; e->bh[d] = e->bh[s2]; e->bhash[d] = e->bhash[s2]; e->bseq[d] = e->bseq[s2]; e->bunk[d] = e->bunk[s2]; }
}
/* NOVA overwrote buffer fb completely (menu): nothing of ours is there any more */
void hud_buffer_lost(u32 fb)
{
    if (fb != OSD0 && fb != OSD1) return;
    int b = bufidx(fb);
    for (int i = 0; i < n_elem; i++) { E[i].bw[b] = 0; E[i].bunk[b] = 0; }
}
/* compat for the emulator test of the pre-night-4 harness: one present = one swap of the LCD back buffer */
void hud_present_hook(void) { hud_swap_begin(osd_back()); hud_swap_end(0); }

/* ---------------- task path: write a changed element into the displayed buffer ---------------- */
#define CHUNK_ROWS 16
/* night 4: the GUI task now holds the lock across a whole swap (possibly milliseconds while the GPU finishes), so the
 * task never spins long with IRQs off: bounded tries, then give up for this tick (counted) */
static int task_lock(u32 *irq)
{
    *irq = irq_lock();
    for (int i = 0; i < 4000; i++) if (lock_try()) return 1;
    irq_restore(*irq); ST.task_lock_fail++; return 0;
}
static void cut(hud_elem *e, int b)        /* a swap interrupted our write into buffer b (task holds no lock here) */
{
    u32 irq; while (!task_lock(&irq)) dly_tsk(1);
    e->bx[b] = e->x; e->by[b] = e->y; e->bw[b] = e->w; e->bh[b] = e->h; e->bunk[b] = 1; e->bseq[b] = 0;
    lock_rel(); irq_restore(irq);
}
static void task_write(hud_elem *e, u32 now, u32 fb, int b, int hidden, u32 s0)
{
    int show = e->want && e->placed && !hidden && (int)(now - e->yield_until) >= 0;
    /* 1. erase a stale rect of ours in the front buffer (moved / hidden) */
    if (e->bw[b] && (!show || e->bx[b] != e->x || e->by[b] != e->y || e->bw[b] != e->w || e->bh[b] != e->h)) {
        u32 irq; if (!task_lock(&irq)) return;
        if (swaps == s0 && osd_front() == fb) erase_in(e, fb, b);
        lock_rel(); irq_restore(irq);
    }
    if (!show) return;
    if (e->bw[b] && e->bseq[b] == e->seq && e->bx[b] == e->x && e->by[b] == e->y) return;   /* already current */
    /* 2. ownership check (read-only, no lock: the hook never writes the displayed buffer) */
    int o = owner(e, fb, b, e->x, e->y, e->w, e->h);
    if (o == OWN_NATIVE) { e->yield_until = now + 250; e->n_yield++; ST.yields++; return; }
    if (swaps != s0) return;
    /* 3. write in chunks; each chunk under the lock with IRQs off; abort if a swap happened */
    u32 k = e->pub & 1; const u32 *s = e->spr[k]; u32 sq = e->seq, hs = HASH0, any = 0;
    for (int r = 0; r < e->h; r += CHUNK_ROWS) {
        int r1 = r + CHUNK_ROWS < e->h ? r + CHUNK_ROWS : e->h;
        u32 irq; if (!task_lock(&irq)) { if (r) cut(e, b); return; }
        int ok = swaps == s0 && osd_front() == fb;
        if (ok) hs = rows_write(fb, e->x, e->y, e->w, r, r1, e->solid ? 0 : s, hs, &any, e->solid);
        lock_rel(); irq_restore(irq);
        if (!ok) { if (r) cut(e, b); return; }   /* buffer became the back buffer mid-element: 'ours, hash unknown'; the next hook rewrites it */
    }
    u32 irq; while (!task_lock(&irq)) dly_tsk(1);
    if (swaps == s0) {
        e->bx[b] = e->x; e->by[b] = e->y; e->bw[b] = e->w; e->bh[b] = e->h; e->bseq[b] = sq;
        e->bhash[b] = hs;
        if (!any) e->bw[b] = 0;
        e->bunk[b] = 0; ST.task_writes++;
    } else { e->bx[b] = e->x; e->by[b] = e->y; e->bw[b] = e->w; e->bh[b] = e->h; e->bunk[b] = 1; e->bseq[b] = 0; }   /* same as cut(), lock already held */
    lock_rel(); irq_restore(irq);
}

/* ---------------- layout (map/native-overlays.md §3) ---------------- */
#define S_BASE   0x01f600c8u       /* settings working copy S */
#define S2_BASE  0x01f5d0c8u       /* UI/camera working struct S2 */
/* DISP. mode S+0x197: 1 info, 3 info+hist, 0 none, 12/13 info+gauge(+hist), 11 gauge, 10 black */
#define IMG_TAB  0x03dfc1acu       /* image rects {y0,y1,x0,x1} logical, LCD monitor style; 0x9f4888 */
typedef struct { short x, y, w, h; } box;
/* native element bands, info on, monitor style, px (layout table pb1 0xb50cca, decoded in tmp/dayHUD/layout/) */
static const box NB_INFO[] = {
    {   8,   8, 706,  54 },             /* row 1: mode, stabiliser, metering, AF area, ..., battery */
    { 100,  62, 468,  54 },             /* row 2 */
    { 560,  62, 152,  54 },             /* row 2 right (type 6 elements) */
    {   8, 116,  64, 108 },             /* left column */
    { 648, 170,  64,  54 },             /* right mid (element 66) */
    {   0, 328, 112,  92 },             /* bottom-left stack incl. touch icon (touch record 0x1037) */
    { 160, 344, 400,  56 },             /* centre band above the bottom row: messages / exposure meter / dial guide (extent G) */
    { 584, 310, 120, 108 },             /* right column, right-aligned at 704 (width G) */
    {   8, 436, 704,  40 },             /* bottom row: Tv, Av, EC, ISO ... */
};
static const box NB_GAUGE = { 232, 216, 256, 48 };   /* level gauge around the image centre (extent G) */
/* default slot positions (first free candidate wins; then 8-px slides) */
typedef struct { short x, y; } pos;
static const pos C_AUDIO_MOVIE[] = { { 208, 404 }, { 608, 224 } };
static const pos C_AUDIO_PHOTO[] = { { 608, 224 }, { 208, 404 } };
static const pos C_CHIP_INFO[]   = { { 208, 120 }, { 208, 224 } };
static const pos C_CHIP_NOINFO[] = { { 208,   8 }, { 208, 120 } };
static const pos C_SCOPE[]       = { { 384, 116 }, { 384,   8 }, { 208, 224 } };

int hud_style(void)
{
    if (p_peek32(UI_APP) != 1 || p_peek16(UI_SCREEN) != 0x1001) return 0;
    int st = HUD_ST_LIVE, m = p_peek8(DISP_MODE);
    if (m == 0 || m == 10 || m == 11) st |= HUD_ST_INFO_OFF;
    if (m == 11 || m == 12 || m == 13) st |= HUD_ST_GAUGE;
    if (m == 3 || m == 13) st |= HUD_ST_HIST;
    if (m == 10) return 0;                                               /* monitor-info black screen: no live view */
    u8 mode = p_peek8(S2_BASE + 0x348);
    if (mode == 0x27 || mode == 0x34 || mode == 0x49) st |= HUD_ST_MOVIE;
    if (p_peek8(S2_BASE + 0x3d1) || p_peek8(S2_BASE + 0x8f7)) st |= HUD_ST_REC;
    if (p_peek8(S2_BASE + 0x24)) st |= HUD_ST_LVF;
    if (p_peek8(S_BASE + ((st & HUD_ST_LVF) ? 0x1c1 : 0x1c2)) == 0) st |= HUD_ST_VF_STYLE;
    return st;
}
void hud_image_rect(int *x0, int *y0, int *x1, int *y1)
{
    u16 asp = p_peek16(S2_BASE + 0x67c);                                 /* 0x100 4:3, 0x200 3:2, 0x300 16:9, 0x400 1:1 */
    switch (asp) {                                                       /* monitor style (px, from the table at 0x3dfc1ac) */
    case 0x200: *x0 = 0;   *y0 = 0;  *x1 = 720; *y1 = 480; break;
    case 0x300: *x0 = 0;   *y0 = 38; *x1 = 720; *y1 = 442; break;
    case 0x400: *x0 = 120; *y0 = 0;  *x1 = 600; *y1 = 480; break;
    default:    *x0 = 40;  *y0 = 0;  *x1 = 680; *y1 = 480; break;
    }
}
static int touch_boxes(int *xywh, int max)
{
    int n = 0;
    for (int i = 0; i < TOUCH_N && n < max; i++) {
        u32 r = TOUCH_REC + (u32)i * 0x254;
        u16 grp = p_peek16(r), code = p_peek16(r + 2); u8 cnt = p_peek8(r + 4);
        if (grp == 0xffff || cnt > 48) continue;
        if (code == 0x1001) continue;                                    /* the touch-AF area = the live-view image itself */
        for (int k = 0; k < cnt && n < max; k++) {
            int x0 = p_peek16(r + 6 + 8 * (u32)k), y0 = p_peek16(r + 8 + 8 * (u32)k), x1 = p_peek16(r + 10 + 8 * (u32)k), y1 = p_peek16(r + 12 + 8 * (u32)k);
            if (x1 < x0 || y1 < y0 || x1 > 360 || y1 > 240) continue;     /* logical 360x240, inclusive; the tabs end at x1 = 360 */
            if ((x1 - x0) >= 300 && (y1 - y0) >= 200) continue;
            xywh[4 * n] = x0 * 2; xywh[4 * n + 1] = y0 * 2; xywh[4 * n + 2] = (x1 - x0 + 1) * 2; xywh[4 * n + 3] = (y1 - y0 + 1) * 2; n++;
        }
    }
    return n;
}
int hud_native_boxes(int *xywh, int max)
{
    int st = hud_style(), n = 0;
    if (!(st & HUD_ST_INFO_OFF))
        for (int i = 0; i < (int)(sizeof NB_INFO / sizeof NB_INFO[0]) && n < max; i++, n++) {
            xywh[4 * n] = NB_INFO[i].x; xywh[4 * n + 1] = NB_INFO[i].y; xywh[4 * n + 2] = NB_INFO[i].w; xywh[4 * n + 3] = NB_INFO[i].h;
        }
    if ((st & HUD_ST_GAUGE) && n < max) { xywh[4 * n] = NB_GAUGE.x; xywh[4 * n + 1] = NB_GAUGE.y; xywh[4 * n + 2] = NB_GAUGE.w; xywh[4 * n + 3] = NB_GAUGE.h; n++; }
    return n + touch_boxes(xywh + 4 * n, max - n);                       /* native histogram (0x102f), touch icon, tabs */
}
static int overlap(int ax, int ay, int aw, int ah, int bx, int by, int bw, int bh) { return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah; }
static int nb[4 * 32], nbn;
static int free_at(hud_elem *self, int x, int y, int w, int h)
{
    if (x < 0 || y < 0 || x + w > SCR_W || y + h > SCR_H) return 0;
    for (int i = 0; i < nbn; i++) if (overlap(x, y, w, h, nb[4 * i], nb[4 * i + 1], nb[4 * i + 2], nb[4 * i + 3])) return 0;
    for (int i = 0; i < n_elem; i++) if (&E[i] != self && E[i].placed && E[i].slot != HUD_SLOT_FIXED && overlap(x, y, w, h, E[i].x, E[i].y, E[i].w, E[i].h)) return 0;
    return 1;
}
int hud_rect_free(int x, int y, int w, int h) { nbn = hud_native_boxes(nb, 32); return free_at(0, x, y, w, h); }
int hud_layout(void)
{
    int st = hud_style(), placed = 0;
    nbn = hud_native_boxes(nb, 32);
    for (int i = 0; i < n_elem; i++) if (E[i].slot != HUD_SLOT_FIXED) E[i].placed = 0;
    for (int i = 0; i < n_elem; i++) {
        hud_elem *e = &E[i];
        if (e->slot == HUD_SLOT_FIXED) { placed += e->placed; continue; }
        const pos *c = 0; int nc = 0, fx = -1, fy = -1;
        switch (e->slot) {
        case HUD_SLOT_AUDIO: if (st & HUD_ST_MOVIE) { c = C_AUDIO_MOVIE; nc = 2; } else { c = C_AUDIO_PHOTO; nc = 2; } break;
        case HUD_SLOT_CHIP:  if (st & HUD_ST_INFO_OFF) { c = C_CHIP_NOINFO; nc = 2; } else { c = C_CHIP_INFO; nc = 2; } break;
        case HUD_SLOT_SCOPE: c = C_SCOPE; nc = 3; break;
        case HUD_SLOT_FRAME_T: fx = 0; fy = 0; break;                    /* the firmware never draws in the 0..7 px margin (safe area 8..712 x 8..472) */
        case HUD_SLOT_FRAME_B: fx = 0; fy = SCR_H - e->h; break;
        case HUD_SLOT_FRAME_L: fx = 0; fy = 0; break;
        case HUD_SLOT_FRAME_R: fx = SCR_W - e->w; fy = 0; break;
        }
        e->placed = 0;
        if (fx >= 0) { e->x = fx; e->y = fy; e->placed = fx + e->w <= SCR_W && fy + e->h <= SCR_H; placed += e->placed; continue; }   /* margin strips: guard only */
        for (int k = 0; k < nc && !e->placed; k++)
            if (free_at(e, c[k].x, c[k].y, e->w, e->h)) { e->x = c[k].x; e->y = c[k].y; e->placed = 1; }
        for (int d = 8; d <= 160 && !e->placed && nc; d += 8) {          /* slide the first candidate vertically */
            if (free_at(e, c[0].x, c[0].y + d, e->w, e->h)) { e->x = c[0].x; e->y = c[0].y + d; e->placed = 1; }
            else if (free_at(e, c[0].x, c[0].y - d, e->w, e->h)) { e->x = c[0].x; e->y = c[0].y - d; e->placed = 1; }
        }
        placed += e->placed;
    }
    return placed;
}
int hud_add_hline(int id, int x0, int x1, int y, int thick, int seg, u32 *sprite)
{
    int n = 0;
    seg &= ~(HUD_ALIGN - 1); x0 &= ~(HUD_ALIGN - 1);
    if (seg <= 0) return 0;
    for (int x = x0; x + seg <= x1; x += seg) {
        hud_elem *e = hud_add(id, HUD_SLOT_FIXED, seg, thick, sprite, 0, 0, 0);
        if (!e) break;
        e->dirty = 0; e->seq = 1; e->want = 1; hud_place(e, x, y); n++;
    }
    return n;
}

/* ---------------- public API ---------------- */
/* build 2: an element of one colour (frame-guide darkening, safe-area lines): no sprite memory; colour may be changed
 * later under hud_lock (then bump seq) */
static u32 solid_dummy;
hud_elem *hud_add_solid(int id, int w, int h, u32 colour)
{
    hud_elem *e = hud_add(id, HUD_SLOT_FIXED, w, h, &solid_dummy, 0, 0, 0);
    if (e) { e->solid = colour; e->dirty = 0; e->seq = 1; }
    return e;
}
hud_elem *hud_add(int id, int slot, int w, int h, u32 *spr0, u32 *spr1, hud_draw_fn draw, void *user)
{
    if (n_elem >= HUD_MAX || !spr0 || w <= 0 || h <= 0 || (w % HUD_ALIGN) || w * h > HUD_MAX_AREA || w > SCR_W || h > SCR_H) return 0;
    if (((u32)spr0 & 3) || (spr1 && ((u32)spr1 & 3))) return 0;
    hud_elem *e = &E[n_elem];
    p_memset(e, 0, sizeof *e);
    e->id = id; e->slot = slot; e->w = w; e->h = h; e->spr[0] = spr0; e->spr[1] = spr1 ? spr1 : spr0; e->nbuf = spr1 ? 2 : 1;
    e->draw = draw; e->user = user; e->dirty = 1;
    if (draw) { p_memset(spr0, 0, (u32)(w * h) * 4); if (spr1) p_memset(spr1, 0, (u32)(w * h) * 4); }   /* draw == 0: static sprite owned/filled by the caller (may be shared) */
    DMB(); n_elem++;
    cur_style = -1;                                                      /* re-flow at the next tick */
    return e;
}
void hud_show(hud_elem *e, int on) { if (e) { e->want = on ? 1 : 0; e->dirty = 1; } }
void hud_invalidate(hud_elem *e) { if (e) e->dirty = 1; }
void hud_place(hud_elem *e, int x, int y) { if (e) { e->x = x & ~(HUD_ALIGN - 1); e->y = y; e->placed = e->x >= 0 && e->y >= 0 && e->x + e->w <= SCR_W && e->y + e->h <= SCR_H; } }
void hud_set_sync(int on) { sync_on = on ? 1 : 0; }
const hud_stats *hud_get_stats(void) { ST.last_front = osd_front(); ST.style = (u32)(cur_style < 0 ? 0 : cur_style); return &ST; }
void hud_suspend(int on) { suspended = on ? 1u : 0u; DMB(); }
void hud_lock(u32 *irq) { while (!task_lock(irq)) dly_tsk(1); }
void hud_unlock(u32 irq) { lock_rel(); irq_restore(irq); }
void hud_show_sync(hud_elem *e, int on)  /* like hud_show, but when it returns the compositor no longer reads e's sprite */
{
    if (!e) return;
    u32 irq; hud_lock(&irq); e->want = on ? 1 : 0; e->dirty = 1; hud_unlock(irq);
}
int hud_installed(void) { return installed; }
/* after a warm restart the firmware image may hold the original bytes again although our state says 'installed'
 * (integration): forget the install then, so the next hud_install() patches again; element registrations are kept */
void hud_recheck(void)
{
    if (!installed) return;
    disp_recheck();
    if (disp_installed()) return;                                        /* still patched (by us): fine */
    installed = 0;
    for (int i = 0; i < n_elem; i++) { E[i].bw[0] = E[i].bw[1] = 0; E[i].bunk[0] = E[i].bunk[1] = 0; }
}

void hud_tick(u32 now)
{
    if (!installed) return;
    int st = hud_style();
    if (st != cur_style) { cur_style = st; hud_layout(); }
    int any_active = 0;
    for (int i = 0; i < n_elem; i++) {
        hud_elem *e = &E[i];
        if (e->dirty && e->want && e->draw) {                            /* render into the unpublished sprite buffer */
            u32 k = e->nbuf == 2 ? (e->pub ^ 1) & 1 : 0;
            e->draw(e, e->spr[k], e->w, e->h, e->user);
            DMB(); e->pub = k; e->seq++; DMB(); e->dirty = 0;
        }
        if (e->want || e->bw[0] || e->bw[1]) any_active = 1;
    }
    if (!any_active || hook_busy) return;                                /* nothing visible or left on screen; or swap hook active */
    u32 fb = osd_front(); if (!fb) return;
    if ((p_peek32(SHADOW_D) & ~0x10000000u) != fb) { ST.front_mismatch++; return; }   /* scan-out is not where we think: write nothing */
    int b = bufidx(fb), hidden = hidden_reason_now();
    u32 s0 = swaps;
    for (int i = 0; i < n_elem; i++) {
        hud_elem *e = &E[i];
        if (!e->want && !e->bw[b]) continue;
        task_write(e, now, fb, b, hidden, s0);
        if (swaps != s0 || hook_busy) return;
    }
}

int hud_install(void)
{
    if (installed) return 1;
    if (!surf_rec()) return -4;
    int r = disp_install();                                              /* the swap funnel carries the composition */
    if (r < 0) return r;
    installed = 1; DMB();
    return 1;
}
void hud_remove(void)
{
    if (!installed) return;
    for (int i = 0; i < n_elem; i++) E[i].want = 0;
    u32 irq; while (!task_lock(&irq)) dly_tsk(1);
    for (int i = 0; i < n_elem; i++) { erase_in(&E[i], OSD0, 0); erase_in(&E[i], OSD1, 1); }
    lock_rel(); irq_restore(irq);
    installed = 0;
    disp_remove();
}
