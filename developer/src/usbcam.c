/* usbcam.c — see usbcam.h. GX80 firmware v1.2, pass eveCAM. NOT RUN ON HARDWARE.
 * Status tags in usbcam.h / map/webcam.md refer to the firmware behaviour relied upon. */
#include "usbcam.h"
#include "native.h"                                /* ui_call: the HDMI manager runs in the UI task */

#ifdef UCAM_HOST                                   /* PC / emulator build of the pure logic: no uncached alias   */
#define UNC(a) ((u32)(a))
static inline void dmb(void) {}
#else
#define UNC(a) ((u32)(a) | 0x10000000u)          /* group-A DRAM uncached alias (loader3 MMU table)   CERTAIN */
static inline void dmb(void) { __asm__ volatile("dmb" ::: "memory"); }
#endif
#define NONE 0xffffffffu

/* The header and the JPEG ring live in NOVA's bss (group A, < 0x10000000). They are only ever accessed through the
 * uncached alias, so the USB DMA (which reads DRAM, not the CPU caches) always sees what was written. ucam_init()
 * cleans+invalidates their cached lines once, so that no dirty line left by NOVA's bss clearing can be written back
 * over a frame later. */
static ucam_hdr hdr_mem __attribute__((aligned(512)));
/* NOVA build 2: the MJPEG ring (3 x 48 KiB) is no longer in NOVA's image: it lives in the R1 work area at
 * UCAM_JPEG_RING, which is free only in memory mode 0x18 (recording-mode live view, map/system-api.md 2.4). The mode is
 * checked at start and before every frame copy; when the camera takes the memory back the frame is dropped and
 * ucam_poll() stops the stream (hdr.last_err = UCAM_E_MEM). The header stays in NOVA's bss (the host scans for it). */
#define UCAM_JPEG_RING (UCAM_ARENA + 0x400000u)
static volatile u32 mem_lost;
/* b24 (owner's snapshots): movie recording keeps memory mode 0x18; playback (mode 0x23) places blocks at CPU
 * 0x08400000 (14 MiB) and 0x0dc00000 (36 MiB) only. So instead of "mode 0x18" the test is now: no block of the memory
 * manager's allocated list (0x03df9670: u8 count, entries {id, handle, size} of 24 B from +4) overlaps NOVA's part of
 * the R1 work area (0x0c000000..0x0cc00000: NV16 slots, JPEG ring, big JPEG output). R1 handles are 0x8xxxxxxx
 * (CPU = handle - 0x80000000), group-A handles 0x1xxxxxxx (CPU = handle & 0x0fffffff). */
#define UCAM_MEMBLK_LIST 0x03df9670u
#define UCAM_OWN_LO      0x0c000000u
#define UCAM_OWN_HI      0x0cc00000u
static int arena_ok(void)
{
    u32 n = p_peek32(UCAM_MEMBLK_LIST) & 0xffu;
    if (n > 32u) return 0;
    for (u32 i = 0; i < n; i++) {
        u32 e = UCAM_MEMBLK_LIST + 4u + 24u * i, h = p_peek32(e + 4), sz = p_peek32(e + 8), c;
        if ((h >> 28) == 8u) c = h - 0x80000000u; else if ((h >> 28) == 1u) c = h & 0x0fffffffu; else continue;
        if (c < UCAM_OWN_HI && c + sz > UCAM_OWN_LO) return 0;
    }
    return 1;
}
#define H ((volatile ucam_hdr *)UNC(&hdr_mem))

static u32 stop_tick, prev_latest = NONE;
static int inited;
int ucam_hud_on, ucam_ui_on;                       /* ucam_ui_on: NOVA menu On/Off switch (pages.c), 1 = running */                                   /* v9: NOVA option, saved as webcam_hud in NOVA.CFG (feat.c EXTRA_ITEMS) */
static void osd_diag(void)                         /* v9: where the PC finds the camera's HUD (read-only, E2 on group A) */
{
    u32 f = ucam_hud_on ? 1u : 0u, a = 0;
    u32 surf = p_peek32(UCAM_FW_OSD_SCREEN + 0x2c);
    if (surf >= 0x01000000u && surf < 0x05000000u && !(surf & 3u)) {
        u32 h = (p_peek16(surf + 0xe) == 1) ? p_peek32(surf + 0x10) : p_peek32(surf + 0x14);
        if (h >= 0x15000000u && h < 0x16000000u) { a = h & 0x0fffffffu; f |= 2u; }
    }
    /* b24 final: with an HDMI sink the TV screen entry has its own 1920x1080 surface record (0x03dc2fc0, stride 7680,
     * buffers 0x16xxxxxx in the owner's real-monitor snapshots movhdmi_idle / real_run2); b9-b24 accepted only
     * 0x15xxxxxx handles, so the TV HUD was never offered and the PC fell back to the rear-screen OSD. */
    u32 lcd = p_peek32(UCAM_FW_DISPOBJ_PTR), tvs = p_peek32(UCAM_FW_TV_SCREEN + 0x2c), ta = 0, twh = 0, tst = 0, to = 0;
    if (tvs >= 0x01000000u && tvs < 0x05000000u && !(tvs & 3u)) {
        u32 h = (p_peek16(tvs + 0xe) == 1) ? p_peek32(tvs + 0x10) : p_peek32(tvs + 0x14);
        u32 wh = p_peek32(tvs + 8), w = wh & 0xffffu, hh = wh >> 16, st = p_peek16(tvs + 0xc);
        if (h >= 0x15000000u && h < 0x18000000u && w && w <= 1920u && hh && hh <= 1080u && st >= w * 4u && st <= 8192u
            && (h & 0x0fffffffu) + st * hh <= 0x08000000u) {
            ta = h & 0x0fffffffu; twh = w | hh << 16; tst = st; f |= 4u;
            /* b38 hardware (exp. 2): reading the +0x14 buffer over E2 stalls the encoder feed after ~20 s, the +0x10
             * buffer read for 3 min clean in both flip states: the PC reads only this one (hdr 0x160) */
            u32 o = p_peek32(tvs + 0x10);
            if (o >= 0x15000000u && o < 0x18000000u && (o & 0x0fffffffu) + st * hh <= 0x08000000u) to = o & 0x0fffffffu;
        }
    }
    H->tvosd_addr = ta; H->tvosd_wh = twh; H->tvosd_stride = tst; H->tvosd_slot0 = to;
    H->osd_addr = a; H->osd_flags = f;
    H->osd_pic_xy = lcd ? p_peek32(lcd + 0x40) : 0; H->osd_pic_wh = lcd ? p_peek32(lcd + 0x48) : 0;
}
static u32 stall_fw, stall_tick;                  /* v2: last encoder count seen by ucam_poll and when it changed */
/* v6 layer-encode state */
static volatile int lay_on;
static void lay_post(int from_cb);
static u32 tvc_on, tvc_tick, tvc_count, lay_ha, lay_ha_tick, rec_change_tick, rec_prev;
#define UCAM_REC_GUARD_MS 1500u
static void tvc_eval(void)                         /* the arbiter sequence of 0x25fcc8 without its recompute */
{
    u32 m = p_call(UCAM_FW_COND_SELECT | 1u, 0, 0, 0, 0);
    p_call(UCAM_FW_COND_APPLY | 1u, m, 0, 0, 0);
    p_call(UCAM_FW_COND_POST | 1u, 0, 0, 0, 0);
}
static void tvc_raise(void) { p_call(UCAM_FW_COND_SET | 1u, 2, 1, 0, 0); tvc_eval(); tvc_on = 1; tvc_count++; tvc_tick = p_ticks(); }
static void tvc_clear(void) { if (!tvc_on) return; p_call(UCAM_FW_COND_SET | 1u, 2, 0, 0, 0); tvc_eval(); tvc_on = 0; }
static volatile u32 lay_posted, lay_base, lay_tick, lay_synced, lay_restart_tick, lay_chg_tick, lay_done_tick, st_armed;
static u32 lay_last_y, rot_y[4];
static u32 lay_desc[8];

/* ------------------------------------------------------------------ helpers */
static void copy_bytes(u32 dst, u32 src, u32 n)          /* no unaligned word access: word loop only if both aligned */
{
    if (((dst | src) & 3u) == 0) {
        volatile u32 *d = (volatile u32 *)dst; const volatile u32 *s = (const volatile u32 *)src;
        u32 w = n >> 2;
        while (w >= 4) { u32 a = s[0], b = s[1], c = s[2], e = s[3]; d[0] = a; d[1] = b; d[2] = c; d[3] = e; d += 4; s += 4; w -= 4; }
        while (w--) *d++ = *s++;
        dst = (u32)d; src = (u32)s; n &= 3u;
    }
    volatile u8 *d8 = (volatile u8 *)dst; const volatile u8 *s8 = (const volatile u8 *)src;
    while (n--) *d8++ = *s8++;
}
static u32 next_seq(void) { u32 s = H->seq + 1u; return s ? s : 1u; }
/* slot to write next: never the newest published one nor (if there are >= 4 slots) the one before it */
static u32 pick_slot(void)
{
    u32 n = H->nslots, l = H->latest, i = (l == NONE) ? n - 1u : l;
    for (u32 k = 0; k < n; k++) {
        i = (i + 1u >= n) ? 0 : i + 1u;
        if (i == l) continue;
        if (n >= 4 && i == prev_latest) continue;
        return i;
    }
    return (l == 0 && n > 1) ? 1u : 0u;
}
static void publish(u32 i, u32 len)
{
    volatile ucam_slot *s = &H->slot[i];
    u32 q = next_seq();
    s->len = len; s->tick = p_ticks();
    dmb(); s->seq = q; dmb();
    prev_latest = H->latest;
    H->latest = i; H->seq = q; H->produced++; H->tick = s->tick; H->now = s->tick;
}
static void reset_ring(u32 fmt, u32 w, u32 h, u32 stride, u32 n, u32 base, u32 size)
{
    H->format = fmt; H->width = (u16)w; H->height = (u16)h; H->stride = stride; H->nslots = n; H->slot_size = size;
    H->latest = NONE; H->produced = 0; H->dropped = 0; H->too_big = 0; H->fw_frames = 0;
    prev_latest = NONE;
    for (u32 i = 0; i < UCAM_NSLOT_MAX; i++) {
        H->slot[i].seq = 0; H->slot[i].len = 0; H->slot[i].tick = 0;
        H->slot[i].addr = i < n ? base + i * size : 0;
    }
}
static int fail(int e) { H->last_err = (u32)e; return e; }

/* ------------------------------------------------------------------ init */
int ucam_init(void)
{
    if (inited) return 0;
#ifndef UCAM_HOST
    p_call(UCAM_FW_DCACHE_CLEAN_INV, (u32)&hdr_mem, sizeof hdr_mem, 0, 0);
#endif
    volatile u32 *w = (volatile u32 *)H;
    for (u32 i = 0; i < UCAM_HDR_SIZE / 4; i++) w[i] = 0;
    H->version = UCAM_VERSION; H->hdr_size = UCAM_HDR_SIZE; H->state = UCAM_ST_OFF; H->latest = NONE;
    H->caps = UCAM_CAP_HD | UCAM_CAP_DIAG | UCAM_CAP_V3 | UCAM_CAP_V4 | UCAM_CAP_V6 | UCAM_CAP_SLOT0;
    dmb(); H->magic = UCAM_MAGIC;                  /* magic last: the host may scan for it */
    inited = 1;
    return 0;
}
u32 ucam_hdr_addr(void) { return (u32)&hdr_mem; }
int ucam_state(void) { return inited ? (int)H->state : UCAM_ST_OFF; }

/* ------------------------------------------------------------------ MJPEG source: the firmware's Wi-Fi LV encoder */
/* Called by the encoder's second worker (0x2fb3fa) as frame(ctx=[0x0200d134], frame_no, buf, len) with
 * buf = CPU (uncached) address of the output buffer object and len = 0x400 reserve + JPEG bytes. The buffer is
 * released right after we return (0x2fb410), and only one frame is in flight at a time ([0x01d7c910+0x24]),
 * so: copy, publish, return quickly. (CERTAIN for the call and the release; JPEG offset 0x400 LIKELY.) */
void ucam_jpeg_cb(u32 ctx, u32 frame_no, u32 buf, u32 len)
{
    (void)ctx;
    if (!inited || H->state != UCAM_ST_RUN || H->format != UCAM_FMT_MJPEG) return;
    H->fw_frames = frame_no;
    if (!arena_ok()) { H->dropped++; if (!lay_on) mem_lost = 1; return; }   /* work memory re-laid: ring gone (layer mode: pause) */
    if (lay_on && p_recording() && !(H->exp & 1u)) { H->dropped++; return; }   /* never write our ring while a movie records */
    if (!buf || len <= UCAM_JPEG_RESERVE + 4u) { H->dropped++; return; }
    u32 src = buf + UCAM_JPEG_RESERVE, n = len - UCAM_JPEG_RESERVE;
    const volatile u8 *p = (const volatile u8 *)src;
    if (p[0] != 0xff || p[1] != 0xd8) { H->dropped++; return; }
    if (n > H->slot_size) { H->too_big++; return; }
    u32 i = pick_slot();
    H->slot[i].seq = 0; dmb();                     /* invalidate before writing (host-side torn-read check) */
#ifndef UCAM_HOST
    if (n >= 4096u && src >= 0x10000000u && src < 0x20000000u) {
        /* b24: 280 KB through the uncached alias costs the encoder output task several ms per frame at 30 fps.
         * The buffer is written by the JPEG hardware only (no dirty CPU lines): invalidate its lines, then read it
         * through the cached alias (burst line fills). */
        u32 cs = src & ~0x10000000u, a0 = cs & ~63u, a1 = (cs + n + 63u) & ~63u;
        p_call(UCAM_FW_DCACHE_CLEAN_INV, a0, a1 - a0, 0, 0);
        src = cs;
    }
#endif
    copy_bytes(UNC(H->slot[i].addr), src, n);
    dmb();
    publish(i, n);
    if (lay_on) {
        u32 et = p_ticks() - lay_tick;
        H->lst_ok++; H->cap_wh = et; lay_done_tick = p_ticks(); st_armed = 1;
        lay_post(1);
    }   /* cap_wh = job->published ms (layer mode) */
}

/* v2 sizes. 640x480 / 320x240 are the firmware's own pairs (0x2df080); 1280x720 / 1920x1080 make the virtual TV
 * monitor HD (see usbcam.h). Default budgets: firmware 0x7333 / 0x3999; HD = 3x the 640x480 budget (same bytes per
 * pixel) for 720p, the allocator-11 limit for 1080p. Aspect = the virtual monitor's aspect for square pixels. */
static const u16 SZ_W[UCAM_NSZ] = {640, 320, 1280, 1920, 960, 3840}, SZ_H[UCAM_NSZ] = {480, 240, 720, 1080, 720, 2160};
static const u32 SZ_BUDGET[UCAM_NSZ] = {0x7333u, 0x3999u, 3u * 0x7333u, UCAM_BUDGET_MAX, 0x10333u, UCAM_BUDGET_MAX};
static u32 cap_disp(void)                          /* display object the WLV capture runs on, 0 = none */
{
    u32 wr = p_peek32(UCAM_FW_LVC + 0x14);
    return wr ? p_peek32(wr + 8) : 0;
}
static void diag(void)                             /* hdr 0x60..0x78: what the firmware captures from (cheap peeks) */
{
    u32 o = cap_disp();
    H->src_obj = o;
    if (o) {
        H->src_info = (H->src_info & 0x30000u) | (p_peek32(o + UCAM_DISP_IDX_OFF) & 0xffu) | ((p_peek32(o + UCAM_DISP_MODE_OFF) & 0xffu) << 8);
        H->layer_wh = p_peek32(o + 0x20 + 0x1c); H->layer_handle = p_peek32(o + 0x20 + 8);
        H->layer_rect = p_peek32(o + 0x20 + 0x28); H->out_wh = p_peek32(o + UCAM_DISP_OUTWH_OFF);
    }
    H->jpeg_wh = p_peek32(UCAM_FW_ENC + UCAM_FW_ENC_LASTWH_OFF);
    if (o) {                                       /* v3: why a capture does (not) reach the encoder */
        H->cap_xy = p_peek32(o + 0x144); H->cap_wh = p_peek32(o + 0x148); H->l0_xy = p_peek32(o + 0x40);
        H->l_en = (p_peek32(o + 0x54) & 0xffffu) | (p_peek32(o + 0x94) & 0xffffu) << 16;   /* 4-aligned words */
        H->obj150 = p_peek32(o + 0x150);
    }
    H->monw_state = p_peek32(UCAM_FW_MONW_ST + 8); H->monw_trans = p_peek32(UCAM_FW_MONW_ST + 0x10);
    H->monw_prohib = p_peek32(UCAM_FW_MONW_ST + 0x18); H->capflags = p_peek32(UCAM_FW_CAPFLAGS);
    H->enc_wh = (p_peek32(UCAM_FW_ENC + 0xc) & 0xffffu) | p_peek32(UCAM_FW_ENC + 0x10) << 16;
}
/* v3: counting wrapper around the firmware's capture listener (AVIO task, display mutex held: count and forward only).
 * listener(arg, obj, status 0 = ok / 1 = dropped by the service, cap_info) - 0x30e262. */
static u32 lwrap_obj;
static void lwrap(u32 arg, u32 obj, u32 status, u32 ci)
{
    if (status) H->lst_fail++; else H->lst_ok++;
    if (ci) H->lst_wh = p_peek32(ci + 0x1c);
    p_call(UCAM_FW_WLV_LISTENER, arg, obj, status, ci);
}
static void lwrap_off(void)
{
    if (lwrap_obj && p_peek32(lwrap_obj + UCAM_DISP_CFGFN_OFF) == (u32)lwrap) p_poke32(lwrap_obj + UCAM_DISP_CFGFN_OFF, UCAM_FW_WLV_LISTENER);
    lwrap_obj = 0;
}
static inline u32 vtfn(u32 obj, u32 off) { return p_peek32(p_peek32(obj) + off); }

/* v4: HD TV output through the firmware's own video-format change (AVIO_ChangeVFmt_by_AVJ, what the HDMI manager
 * calls on a hot-plug, 0x328948); restored with the saved configuration on stop. */
static u32 vf_saved[UCAM_VFMT_WORDS];
static int vf_on, pend;
static u32 pend_code, pend_flags, pend_budget, pend_tick, pend_user_budget;
static u32 att_saved[12], att_on, att_hpd_saved, att_cfg[12], att_dcfg[12], att_hpd_patched;
static const u8 HPD_ORIG[4] = {0xf6, 0x48, 0x40, 0x78}, HPD_ON[4] = {0x01, 0x20, 0x70, 0x47};   /* movs r0,#1; bx lr */
/* b38 regression (1080p froze after 18 s, camera and USB wedged): b25 dropped this patch as "4K/720p only", but every
 * clean 1080p run (att9, att13: 3 min) had it. The selector (one caller 0x2882c6, the main state machine's HDMI decision)
 * returns its input index unless a 4K index meets a sink capability; with the virtual cable there is no EDID, so a
 * re-evaluation may pick another output timing than the 1080p we requested. Restored: index 8 (1080p) while the virtual
 * cable is on. */
static const u8 FMT_ORIG[4] = {0xf0, 0xb5, 0x45, 0x4c}, FMT_1080[4] = {0x08, 0x20, 0x70, 0x47};   /* movs r0,#8; bx lr */
static u32 fmt_patched;
static void fmt_force(int on)
{
    const volatile u8 *p = (const volatile u8 *)UCAM_FMT_SITE;
    if (on && p[0] == FMT_ORIG[0] && p[1] == FMT_ORIG[1] && p[2] == FMT_ORIG[2] && p[3] == FMT_ORIG[3]) {
        p_code_patch(UCAM_FMT_SITE, FMT_1080, 4); fmt_patched = 1;
    } else if (!on && fmt_patched) {
        if (p[0] == FMT_1080[0] && p[1] == FMT_1080[1] && p[2] == FMT_1080[2] && p[3] == FMT_1080[3]) p_code_patch(UCAM_FMT_SITE, FMT_ORIG, 4);
        fmt_patched = 0;
    }
}
static void hpd_force(int on)
{
    const volatile u8 *p = (const volatile u8 *)UCAM_HPD_SITE;
    if (on && p[0] == HPD_ORIG[0] && p[1] == HPD_ORIG[1] && p[2] == HPD_ORIG[2] && p[3] == HPD_ORIG[3]) {
        p_code_patch(UCAM_HPD_SITE, HPD_ON, 4); att_hpd_patched = 1;
    } else if (!on && att_hpd_patched) {
        if (p[0] == HPD_ON[0] && p[1] == HPD_ON[1] && p[2] == HPD_ON[2] && p[3] == HPD_ON[3]) p_code_patch(UCAM_HPD_SITE, HPD_ORIG, 4);
        att_hpd_patched = 0;
    }
}
/* b24 att2: called from NOVA's task, the manager's request blocked it for > 12 s (the transition waits for the UI
 * task, where the manager normally runs: 0x288e42 from the UI message loop). So the request is queued to the UI task
 * (native.c ui_call, hook 0xa355c) and NOVA does not wait; its pending start polls for the HD TV layer as before. */
static void att_request(u32 *cfg)
{
    if (ui_hook_active() || ui_hook_enable() == 0) {
        if (ui_call(UCAM_FW_HDMI_REQUEST | 1u, (u32)cfg, 0, 0, 0) > 0) return;
    }
    p_call(UCAM_FW_HDMI_REQUEST | 1u, (u32)cfg, 0, 0, 0);   /* fallback (may block NOVA's task for a while) */
}
static void att_detach(void)                       /* v10: the manager's own transition back to the saved request */
{
    if (!att_on) return;
    for (u32 i = 0; i < 12; i++) att_dcfg[i] = att_saved[i];
    hpd_force(0);                                  /* the virtual sink goes away first, as with a real unplug */
    fmt_force(0);
    p_poke8(UCAM_FW_HDMI_HPD, (u8)att_hpd_saved);
    att_request(att_dcfg);
    att_on = 0;
}
static void vf_revert(void)
{
    att_detach();
    if (!vf_on) return;
    u32 c[UCAM_VFMT_WORDS];
    for (u32 i = 0; i < UCAM_VFMT_WORDS; i++) c[i] = vf_saved[i];
    p_call(UCAM_FW_VFMT_CHANGE | 1u, (u32)c, 1, 0, 0);
    vf_on = 0;
}
static int start_now(u32 code, u32 flags, u32 b);
/* v6: encode the TV layer from memory */
/* v6 big output buffer: allocator 11 is pointed at the R1 arena while the layer encoder runs (list empty = no buffer
 * outstanding, checked before switching and before restoring); restored on stop (retried by ucam_poll if busy). */
static u32 a11_saved[4], a11_on, a11_restore_pending;
static int a11_idle(void) { return p_peek32(UCAM_FW_ALLOC11 + 0x14) == UCAM_FW_ALLOC11 + 0x14; }
static int a11_big(void)
{
    u32 A = UCAM_FW_ALLOC11;
    if (a11_on || p_peek32(A) != UCAM_ALLOC11_VT || p_peek32(A + 0xc) != UCAM_ALLOC11_BASE ||
        p_peek32(A + 0x10) != UCAM_ALLOC11_SIZE || !a11_idle() || (p_peek32(A + 0x20) & 0x00ff0000u) ||
        (p_peek32(A + 0x24) & 0x0000ff00u)) return 0;          /* ring-mode flag bytes +0x22 / +0x25 must be 0 */
    a11_saved[0] = p_peek32(A + 0xc); a11_saved[1] = p_peek32(A + 0x10);
    a11_saved[2] = p_peek32(A + 0x30); a11_saved[3] = p_peek32(A + 0x34);
    u32 h = UCAM_BIGOUT_CPU | 0x10000000u;          /* group-A handle; the worker hands CPU uncached addresses on */
#ifndef UCAM_HOST
    p_call(UCAM_FW_DCACHE_CLEAN_INV, UCAM_BIGOUT_CPU, UCAM_BIGOUT_SIZE, 0, 0);
#endif
    p_poke32(A + 0x10, UCAM_BIGOUT_SIZE); p_poke32(A + 0xc, h); p_poke32(A + 0x30, h); p_poke32(A + 0x34, h);
    a11_on = 1;
    return 1;
}
static void a11_restore(void)
{
    u32 A = UCAM_FW_ALLOC11;
    if (!a11_on) { a11_restore_pending = 0; return; }
    if (!a11_idle() || p_peek32(UCAM_FW_ENC + 4)) { a11_restore_pending = 1; return; }   /* still in use: retry later */
    p_poke32(A + 0xc, a11_saved[0]); p_poke32(A + 0x10, a11_saved[1]); p_poke32(A + 0x30, a11_saved[2]); p_poke32(A + 0x34, a11_saved[3]);
    a11_on = 0; a11_restore_pending = 0;
}
static void lay_post(int from_cb)                  /* from_cb: 0 = NOVA poll, 1 = frame callback */
{
    if (!lay_on) return;
    if (!p_peek32(UCAM_FW_ENC + 4)) {              /* encoder stopped behind our back (mode change, recording): restart */
        u32 t0 = p_ticks();
        if (!from_cb && t0 - lay_restart_tick >= 2000u && !p_peek32(UCAM_FW_ENC)) {
            lay_restart_tick = t0; lay_synced = 0;
            p_call(UCAM_FW_ENC_ONOFF | 1u, 1, 0, 0, 0);
        }
        return;
    }
    if (!arena_ok()) return;                       /* our arena part taken by the camera: pause */
    if (H->exp & 4u) return;                       /* experiment: attach only, no encoding (memory scans) */
    if ((H->exp & 8u) && p_ticks() - lay_tick < (H->exp >> 16)) return;   /* experiment: rate cap (ms between jobs) */
    /* b24 hardware: encoding during a movie recording corrupted the rear screen and ended the recording (the movie path
     * uses the R1 work area / the converter although the block list does not show it). So: no job while recording and
     * for UCAM_REC_GUARD_MS after a recording starts or stops; the PC repeats the last frame. */
    if (p_recording() || p_ticks() - rec_change_tick < UCAM_REC_GUARD_MS) {
        u32 x = H->exp;                            /* experiments: encode during recording, at a limited rate */
        if (!(x & 1u) || p_ticks() - lay_tick < (x >> 16)) return;
    }
    if (!lay_synced) {                             /* b24 fix: the start job 0x2fb3d4 zeroes the job counter [+0x44] */
        lay_base = p_peek32(UCAM_FW_ENC + 0x44); lay_posted = 0; lay_synced = 1;   /* -> take the base only now */
    }
    if (p_peek32(UCAM_FW_ENC + 0x44) - lay_base != lay_posted) {        /* previous job not yet taken by the worker */
        if (!from_cb && p_ticks() - lay_tick >= 1000u) lay_synced = 0;  /* b24 att4: lost / counter reset -> resync */
        return;
    }
    if (!from_cb && p_peek32(UCAM_FW_ENC + 0x24) != 0) return;         /* a frame is still in the output stage */
    u32 t = p_ticks();
    if (t - lay_tick < UCAM_LAY_MIN_MS) return;
    u32 tv = p_peek32(UCAM_FW_DISPOBJ_PTR + 4);
    if (!tv) return;
    if (p_peek32(tv + UCAM_DISP_OTYPE_OFF) != 3) return;   /* no TV output right now: pause (the PC repeats the last frame) */
    u32 nd[8];
    for (u32 i = 0; i < 8; i++) nd[i] = p_peek32(tv + 0x20 + 4 * i);
    if (!nd[2] || !(nd[7] & 0xffffu)) return;
    /* att10: a LAYOUT change is format / stride / size (then wait 100 ms for the re-layout). A changing buffer address is
     * the display's buffer rotation (multi-buffered at 4K with the full attach: a new Y address every frame): encode the
     * buffer the display has just switched to (freshly completed, valid for the longest time), i.e. post right after a
     * swap; with a single buffer (1080p) post on time. */
    if (nd[0] != lay_desc[0] || nd[5] != lay_desc[5] || nd[7] != lay_desc[7]) {
        if (lay_desc[7]) H->lay_changes++;
        for (u32 i = 0; i < 8; i++) lay_desc[i] = nd[i];
        lay_chg_tick = p_ticks();
        return;
    }
    if (p_ticks() - lay_chg_tick < 100u) return;
    {
        u32 k;                                     /* rotation depth seen (diag, hdr 0xc8 in layer mode) */
        for (k = 0; k < 4 && rot_y[k] && rot_y[k] != nd[2]; k++) ;
        if (k < 4 && !rot_y[k]) { rot_y[k] = nd[2]; H->l0_xy = k + 1; }
    }
    if (nd[2] == lay_last_y && p_ticks() - lay_tick < 45u) return;   /* wait for the next swap (or time out: 1 buffer) */
    lay_last_y = nd[2];
    for (u32 i = 0; i < 8; i++) lay_desc[i] = nd[i];
    lay_tick = t; lay_posted++;
    /* att11: at 4K the TV layer is double-buffered and the JPEG encode (~32 ms) outlives the buffer (rewritten 33 ms after
     * completion). Flag 0 = the worker's own resize path (0x2fb4a8): the hardware converter first copies the layer into
     * the encoder's scratch (allocator 4, size = aspect fit of word0 into the encoder size = 1:1 here), then encodes
     * from that copy -> the layer buffer is only read for the copy. 1080p (single buffer, 7 ms) keeps flag 1. */
    /* att12: the copy-first path is too slow at 4K (62 ms). Instead the job carries the TV layer's own buffer object
     * (layer +0x2c = obj +0x4c, the reference the display holds, set_layer 0x30d9e0): the worker takes a reference when
     * the job is queued (0x2fb734) and drops it after the encode (0x2fb4fc), as the Wi-Fi path does with its capture
     * buffers, so the camera's buffer pool cannot recycle that buffer while it is being encoded. */
    u32 copy_first = (H->exp & 16u) != 0;
    u32 bo = (H->exp & 32u) ? 0u : p_peek32(tv + 0x20 + 0x2c);
    if (bo && (bo < 0x01000000u || bo >= 0x05000000u || (bo & 3u))) bo = 0;       /* not a plausible object: no reference */
    if (p_call(UCAM_FW_ENC_JOB | 1u, lay_desc[7], (u32)lay_desc, bo, copy_first ? 0u : 1u) != 0) lay_posted--;   /* pool full: retry later */
    H->st_posted = bo;                             /* diag: buffer object of the last job */
}
static int lay_start(u32 code, u32 b, u32 user_budget)
{
    u32 tab = UCAM_FW_CBTAB;
    if (p_peek32(UCAM_FW_ENC) != 0) return UCAM_E_BUSY;
    u32 small = H->exp & 2u, ring = UCAM_JPEG_RING, slot, nsl = UCAM_JPEG_NSLOT;
    if (small) {                                   /* experiment: nothing in the R1 work area */
        u32 A = UCAM_FW_ALLOC11;
        if (p_peek32(A + 0xc) != UCAM_ALLOC11_BASE || p_peek32(A + 0x10) != UCAM_ALLOC11_SIZE || !a11_idle()) return UCAM_E_BUSY;
        a11_saved[0] = p_peek32(A + 0xc); a11_saved[1] = p_peek32(A + 0x10);
        a11_saved[2] = p_peek32(A + 0x30); a11_saved[3] = p_peek32(A + 0x34);
        p_poke32(A + 0x10, UCAM_SMALL_A11); a11_on = 1;   /* two 0x2c400 output buffers at most */
        b = UCAM_SMALL_BUDGET; ring = UCAM_SMALL_RING; slot = UCAM_SMALL_SLOT; nsl = 2;
        H->src_info |= 0x200000u;                  /* bit 21: small-buffer experiment */
    } else if (a11_big()) {                        /* quality: budget up to UCAM_BUDGET_BIG */
        u32 px = (u32)SZ_W[code] * SZ_H[code];
        b = user_budget ? user_budget : px >= 3840u * 2160u ? UCAM_BUDGET_BIG : px >= 1920u * 1080u ? 0x50000u : 0x28000u;
        if (b > UCAM_BUDGET_BIG) b = UCAM_BUDGET_BIG;
        H->src_info |= 0x100000u;                  /* bit 20: big output buffer in use */
    }
    p_call(UCAM_FW_ENC_SIZE | 1u, SZ_W[code], SZ_H[code], 0, 0);
    p_call(UCAM_FW_ENC_BUDGET | 1u, b, 0, 0, 0);
    H->budget = b; H->lst_ok = H->lst_fail = H->lst_wh = 0;
#ifndef UCAM_HOST
    slot = small ? UCAM_SMALL_SLOT : a11_on ? UCAM_JPEG_SLOT_BIG : UCAM_JPEG_SLOT_HD;
    p_call(UCAM_FW_DCACHE_CLEAN_INV, ring, nsl * slot, 0, 0);
#else
    slot = small ? UCAM_SMALL_SLOT : a11_on ? UCAM_JPEG_SLOT_BIG : UCAM_JPEG_SLOT_HD;
#endif
    reset_ring(UCAM_FMT_MJPEG, SZ_W[code], SZ_H[code], 0, nsl, ring, slot);
    H->state = UCAM_ST_RUN; dmb();
    p_poke32(tab + UCAM_FW_CB_FRAME_OFF, (u32)ucam_jpeg_cb);
    lay_base = 0; lay_posted = 0; lay_synced = 0; lay_tick = p_ticks() - UCAM_LAY_MIN_MS;
    for (u32 i = 0; i < 8; i++) lay_desc[i] = 0;
    lay_chg_tick = 0; lay_done_tick = p_ticks(); st_armed = 0; H->st_count = 0; H->lay_changes = 0;
    lay_last_y = 0; rot_y[0] = rot_y[1] = rot_y[2] = rot_y[3] = 0; H->l0_xy = 0;
    H->host_alive = 0; lay_ha = 0; lay_ha_tick = p_ticks(); tvc_count = 0;
    lay_on = 1;
    p_call(UCAM_FW_ENC_ONOFF | 1u, 1, 0, 0, 0);
    H->src_info = (H->src_info & 0x300000u) | 0x40000u | 1u;   /* bit 18: layer-encode mode; source TV */
    stall_fw = p_peek32(UCAM_FW_ENC + 0x44); stall_tick = p_ticks();
    return 0;
}
static void capwin_off(void);
int ucam_start_mjpeg(int size, u32 budget)
{
    if (!inited) ucam_init();
    u32 code = (u32)size & 0xfu, flags = (u32)size & 0xf0u;
    if (code >= UCAM_NSZ) return fail(UCAM_E_CFG);
    if (H->state != UCAM_ST_OFF) return fail(UCAM_E_STATE);
    if (p_peek32(UCAM_FW_ENC) != 0 || p_peek32(UCAM_FW_LVC + 0x10) != 0) return fail(UCAM_E_BUSY);  /* Wi-Fi LV on */
    u32 tab = UCAM_FW_CBTAB;
    /* b25: the webcam is 1080p from the HDMI path only (owner). 720p / 2160p needed the output-format selector patch
     * (without an EDID the firmware picks 1080p by itself), 2160p wedged the camera at 30 fps (map/webcam.md 9.9), and
     * the classic MONW modes (640x480, 320x240, 960x720, MONW HD experiments) are no longer offered: refused here, so
     * their code below is unreachable. */
    if (code != UCAM_SZ_1920 || ((u32)size & (UCAM_F2_VFMT | UCAM_F2_LAYERJPEG)) != (UCAM_F2_VFMT | UCAM_F2_LAYERJPEG))
        return fail(UCAM_E_CFG);
    if (p_peek32(tab + 4) == 0 && p_peek32(tab + UCAM_FW_CB_FRAME_OFF) == 0)
        p_call(UCAM_FW_LV_INIT | 1u, 0, 0, 0, 0);  /* not registered yet: firmware's own one-time init */
    if (p_peek32(tab + 4) != UCAM_FW_CB_START_ORIG || p_peek32(tab + 8) != UCAM_FW_CB_STOP_ORIG ||
        p_peek32(tab + UCAM_FW_CB_FRAME_OFF) != UCAM_FW_CB_FRAME_ORIG) return fail(UCAM_E_ORIG);
    if (p_peek32(UCAM_FW_LVC + 0xc) != 1) return fail(UCAM_E_NOOBJ);  /* capture enable: set on recording-mode entry */
    if (!arena_ok() || p_recording()) return fail(UCAM_E_MEM);       /* ring in the R1 work area: plain live view only */
    u32 b = budget ? budget : SZ_BUDGET[code];
    if (b > UCAM_BUDGET_MAX) b = UCAM_BUDGET_MAX;   /* output buffer = 0x400 + 4*b must fit allocator 11 (0x80000) */
    if ((u32)size & UCAM_F2_VFMT) {                /* v4: real HD TV output first (asynchronous), capture later */
        u32 fmt = 4u;                              /* 1080p */
        if (p_peek32(UCAM_FW_VFMT_MERGE) != 0) return fail(UCAM_E_CFG);
        if (((u32)size & UCAM_F2_ATTACH) && p_peek32(UCAM_FW_VFMT_CFG + 0xc) != 3) {   /* v10: virtual attach */
            u32 st = p_peek32(UCAM_FW_HDMI_MGR + 8);
            if (st > 1u) return fail(UCAM_E_BUSY);  /* manager in a transition */
            u32 *c = att_cfg;
            for (u32 i = 0; i < 12; i++) { att_saved[i] = p_peek32(UCAM_FW_HDMI_CFG + 4 * i); c[i] = 0; }
            c[0] = 1; c[1] = 4; c[2] = 4u; c[7] = 2; c[8] = 1;
            att_on = 1;
            att_hpd_saved = p_peek8(UCAM_FW_HDMI_HPD);
            p_poke8(UCAM_FW_HDMI_HPD, 1);           /* b24 att_idle: without it the main state machine re-evaluated
                                                       HDMI as unplugged within seconds and detached again */
            hpd_force(1);                           /* att3: the byte gets rewritten from the real HPD line */
            fmt_force(1);                           /* re-evaluations keep 1080p (as in every clean 1080p run) */
            att_request(c);
        } else if (p_peek32(UCAM_FW_VFMT_CFG + 0xc) != 3) {  /* no real HDMI output: switch the TV output as a hot-plug does */
            u32 c[UCAM_VFMT_WORDS];
            for (u32 i = 0; i < UCAM_VFMT_WORDS; i++) c[i] = vf_saved[i] = p_peek32(UCAM_FW_VFMT_CFG + 4 * i);
            c[1] = fmt; c[3] = 3; c[5] = 2;            /* size, ext = HDMI, rate: the values a 1080p monitor gave */
            p_call(UCAM_FW_VFMT_CHANGE | 1u, (u32)c, 1, 0, 0);
            vf_on = 1;
        }
        pend = 1; pend_code = code; pend_flags = flags | UCAM_F_FORCE_TV | ((u32)size & (UCAM_F2_LAYERJPEG | UCAM_F2_TVCOND)); pend_budget = b; pend_tick = p_ticks();
        H->last_err = 0; H->mode = code | flags | ((u32)size & 0xff00u); H->src_info = 0; pend_user_budget = budget;
        reset_ring(UCAM_FMT_MJPEG, SZ_W[code], SZ_H[code], 0, UCAM_JPEG_NSLOT, UCAM_JPEG_RING, UCAM_JPEG_SLOT_HD);
        H->state = UCAM_ST_RUN;                       /* "starting": no frames until ucam_poll has started the capture */
        return 0;
    }
    H->mode = 0;
    return start_now(code, flags, b);
}
static int start_now(u32 code, u32 flags, u32 b)
{
    u32 tab = UCAM_FW_CBTAB;
    u32 hd = code >= UCAM_SZ_1280, slot = hd ? UCAM_JPEG_SLOT_HD : UCAM_JPEG_SLOT, keep = hd && (flags & UCAM_F_KEEP_MON);
#ifndef UCAM_HOST
    p_call(UCAM_FW_DCACHE_CLEAN_INV, UCAM_JPEG_RING, UCAM_JPEG_NSLOT * slot, 0, 0);
#endif
    mem_lost = 0;
    u32 w = SZ_W[code], h = SZ_H[code];
    p_call(UCAM_FW_ENC_SIZE | 1u, keep ? 640u : w, keep ? 480u : h, 0, 0);   /* keep: the firmware sees 640x480 */
    p_call(UCAM_FW_ENC_BUDGET | 1u, b, 0, 0, 0);
    H->budget = b; H->last_err = 0; H->mode = (H->mode & 0xff00u) | code | flags; H->lst_ok = 0; H->lst_fail = 0; H->lst_wh = 0;
    H->src_obj = 0; H->src_info = 0; H->layer_wh = 0; H->layer_handle = 0; H->layer_rect = 0; H->out_wh = 0; H->jpeg_wh = 0;
    reset_ring(UCAM_FMT_MJPEG, w, h, 0, UCAM_JPEG_NSLOT, UCAM_JPEG_RING, slot);
    H->state = UCAM_ST_RUN; dmb();
    p_poke32(tab + UCAM_FW_CB_FRAME_OFF, (u32)ucam_jpeg_cb);   /* Thumb function: address already has bit 0 */
    u32 tv = p_peek32(UCAM_FW_DISPOBJ_PTR + 4), forced = 0;     /* display objects {LCD, TV} at 0x01d766ac */
    if ((flags & UCAM_F_FORCE_TV) && tv && p_peek32(tv + UCAM_DISP_IDX_OFF) == 1 && (p_peek32(tv + 0x150) & 0xff000000u) &&
        p_peek32(tv + UCAM_DISP_OTYPE_OFF) == 3) {
        p_poke32(tv + UCAM_DISP_OTYPE_OFF, 2); forced = 1;   /* 0x30e95e: not "type 3" -> the TV wrapper is used */
    }
    p_call(UCAM_FW_LV_START | 1u, 0, 0, 0, 0);
    if (forced) {
        if (p_peek32(tv + UCAM_DISP_OTYPE_OFF) == 2) p_poke32(tv + UCAM_DISP_OTYPE_OFF, 3);
        if (cap_disp() == tv && p_peek32(tv + UCAM_DISP_MODE_OFF) == 1)
            p_call(vtfn(tv, UCAM_DISP_SETMODE_VT), tv, 0, 0, 0);   /* back to the real HDMI spec: genuine layer */
        H->src_info |= 0x20000u;
    }
    /* HD: 0x2df1f6 gave the virtual monitor the firmware's 4:3 aspect (0x6b73c8); make it 16:9 so that its pixels are
     * square. Only on the TV object in virtual mode (with HDMI in use the firmware captures the LCD instead: then the
     * picture is the LCD's, upscaled - reported in src_info, nothing changed). set_size re-runs the layout itself. */
    u32 o = cap_disp();
    if (keep) p_call(UCAM_FW_ENC_SIZE | 1u, w, h, 0, 0);   /* plain store; the worker reads it per frame (0x2fb436) */
    if (o && !(flags & UCAM_F_NO_LWRAP) && p_peek32(o + UCAM_DISP_CFGFN_OFF) == UCAM_FW_WLV_LISTENER) {
        lwrap_obj = o; p_poke32(o + UCAM_DISP_CFGFN_OFF, (u32)lwrap);
    }
    if (hd && !keep && !forced && !(flags & UCAM_F_FW_ASPECT) && o && p_peek32(o + UCAM_DISP_IDX_OFF) == 1 && p_peek32(o + UCAM_DISP_MODE_OFF) == 1) {
        u16 a[4] = {16, 9, (u16)w, (u16)h};
        p_call(vtfn(o, UCAM_DISP_SETSIZE_VT), o, (u32)a, 0, 0);
        H->src_info |= 0x10000u;
    }
    diag();
    stall_fw = p_peek32(UCAM_FW_ENC + 0x44); stall_tick = p_ticks();
    return 0;
}

/* ------------------------------------------------------------------ NV16 source: MONW capture into ring slots */
typedef struct ubuf ubuf;
typedef struct { int (*addref)(ubuf *); int (*release)(ubuf *); int (*u8_)(ubuf *); int (*getinfo)(ubuf *, u32 *);
                 int (*u10)(ubuf *); int (*map)(ubuf *); } ubuf_vt;
struct ubuf { const ubuf_vt *vt; u32 refs, handle, size, idx; };
typedef struct ualloc ualloc;
typedef struct { int (*addref)(ualloc *); int (*release)(ualloc *); int (*u8_)(ualloc *); ubuf *(*alloc)(ualloc *, u32); } ualloc_vt;
struct ualloc { const ualloc_vt *vt; };

static int b_ref(ubuf *b) { return (int)++b->refs; }
static int b_unref(ubuf *b) { if (b->refs) b->refs--; return 0; }
static int b_nop(ubuf *b) { (void)b; return 0; }
static int b_info(ubuf *b, u32 *o) { o[0] = 0; o[1] = b->handle; o[2] = b->size; return 0; }  /* type 0: no page enabling */
static const ubuf_vt UB_VT = { b_ref, b_unref, b_nop, b_info, b_nop, b_nop };
static int a_ref(ualloc *a) { (void)a; return 1; }
static int a_nop(ualloc *a) { (void)a; return 0; }
static ubuf rbuf[UCAM_NSLOT_MAX];
static ubuf *a_alloc(ualloc *a, u32 size)            /* AVIO task, before every MonwDump; must never return 0 */
{
    (void)a;
    u32 i = pick_slot();
    if (size > rbuf[i].size) H->dropped++;          /* cannot happen with clip = 0 and a fixed rectangle */
    H->slot[i].seq = 0; dmb();                     /* the hardware is about to overwrite this slot */
    return &rbuf[i];
}
static const ualloc_vt UA_VT = { a_ref, a_nop, a_nop, a_alloc };
static ualloc ualloc_obj = { &UA_VT };
/* listener(arg, obj, status, ci): AVIO task with the display object's mutex held -> never call cap_* here.
 * ci+0x08 = Y handle of the completed buffer.                                                        CERTAIN */
static void raw_listener(void *arg, void *obj, int status, const u32 *ci)
{
    (void)arg; (void)obj;
    if (!inited || H->state != UCAM_ST_RUN || H->format != UCAM_FMT_NV16) return;
    H->fw_frames++;
    if (status != 0) { H->dropped++; return; }
    for (u32 i = 0; i < H->nslots; i++)
        if (rbuf[i].handle == ci[2]) { publish(i, UCAM_RAW_BYTES); return; }
    H->dropped++;
}
typedef struct { ualloc *alloc; void *arg; void *fn; u32 u0c, format; short x, y; u16 w, h; u8 clip, pad[3]; } ucap_cfg;

int ucam_start_raw(void)
{
    if (!inited) ucam_init();
    if (H->state != UCAM_ST_OFF) return fail(UCAM_E_STATE);
    if (p_peek32(UCAM_FW_MEMMODE) != 0x18 || !p_arena_free()) return fail(UCAM_E_MEM);
    u32 obj = p_peek32(UCAM_FW_DISPOBJ_PTR);
    if (!obj) return fail(UCAM_E_NOOBJ);
    reset_ring(UCAM_FMT_NV16, UCAM_RAW_W, UCAM_RAW_H, UCAM_RAW_STRIDE, 4, UCAM_ARENA, UCAM_RAW_BYTES);
    for (u32 i = 0; i < 4; i++) {
        rbuf[i].vt = &UB_VT; rbuf[i].refs = 0; rbuf[i].idx = i; rbuf[i].size = UCAM_RAW_BYTES;
        rbuf[i].handle = (UCAM_ARENA + i * UCAM_RAW_BYTES) | 0x10000000u;     /* bus handle of group-A DRAM LIKELY */
    }
    ucap_cfg cfg;
    for (u32 i = 0; i < sizeof cfg; i++) ((u8 *)&cfg)[i] = 0;
    u32 d = obj + 0x20;                                                     /* layer 0 descriptor */
    cfg.alloc = &ualloc_obj; cfg.fn = (void *)raw_listener; cfg.u0c = 30; cfg.format = 1;
    cfg.x = (short)p_peek16(d + 0x20); cfg.y = (short)p_peek16(d + 0x22);
    cfg.w = UCAM_RAW_W; cfg.h = UCAM_RAW_H; cfg.clip = 0;
    H->state = UCAM_ST_RUN; dmb();
    int rc = (int)p_call(vtfn(obj, 0x5c), obj, (u32)&cfg, 0, 0);           /* cap_config: -6 = service busy */
    if (rc == 0) rc = (int)p_call(vtfn(obj, 0x60), obj, 0, 0, 0);          /* cap_start */
    if (rc) { H->state = UCAM_ST_OFF; return fail(rc == -6 ? UCAM_E_BUSY : UCAM_E_CFG); }
    return 0;
}

/* ------------------------------------------------------------------ stop / poll */
int ucam_stop(void)
{
    if (!inited || H->state != UCAM_ST_RUN) return fail(UCAM_E_STATE);
    if (pend) { pend = 0; H->state = UCAM_ST_STOPPING; stop_tick = p_ticks(); return 0; }   /* capture never started */
    tvc_clear();                                   /* experiment: camera-mode condition 2 back off */
    if (lay_on) { lay_on = 0; p_call(UCAM_FW_ENC_ONOFF | 1u, 0, 0, 0, 0); }   /* v6: no WLV client was started */
    else if (H->format == UCAM_FMT_MJPEG) { p_call(UCAM_FW_LV_STOP | 1u, 0, 0, 0, 0); lwrap_off(); capwin_off(); }
    else { u32 obj = p_peek32(UCAM_FW_DISPOBJ_PTR); if (obj) p_call(vtfn(obj, 0x64), obj, 0, 0, 0); }
    H->state = UCAM_ST_STOPPING; stop_tick = p_ticks();
    return 0;
}
static void finish_stop(void)
{
    vf_revert();                                   /* v4: TV output back to the saved configuration (no-op if unused) */
    a11_restore();                                 /* v6: JPEG output allocator back (retried by ucam_poll if busy) */
    if (H->format == UCAM_FMT_MJPEG) {
        u32 a = UCAM_FW_CBTAB + UCAM_FW_CB_FRAME_OFF;
        if (p_peek32(a) == (u32)ucam_jpeg_cb) p_poke32(a, UCAM_FW_CB_FRAME_ORIG);
        if (p_peek32(UCAM_FW_ENC) == 0) {           /* back to the firmware defaults for a later Wi-Fi session */
            p_call(UCAM_FW_ENC_SIZE | 1u, 640, 480, 0, 0); p_call(UCAM_FW_ENC_BUDGET | 1u, 0x7333, 0, 0, 0);
            u32 o = H->src_obj;                     /* v2: virtual monitor back to the dump state {4:3, 640x480}; */
            if (o && p_peek32(o + UCAM_DISP_IDX_OFF) == 1 && p_peek32(o + UCAM_DISP_MODE_OFF) == 0 &&
                p_peek32(o + UCAM_DISP_OUTWH_OFF) != (640u | 480u << 16)) {   /* mode 0 now: no re-layout is notified */
                u16 a[4] = {4, 3, 640, 480};
                p_call(vtfn(o, UCAM_DISP_SETSIZE_VT), o, (u32)a, 0, 0);
            }
        }
    }
    H->state = UCAM_ST_OFF;
}
/* v5 diagnostic: capture window override on the display object the WLV capture runs on. The per-frame path 0x30e2be
 * reads cfg clip (obj+0x140) and rect (obj+0x138 x|y, obj+0x13c w|h) at every dump; 0x30e1e2 skips its re-clip check
 * with clip off. */
static u32 cw_obj;
static int capwin(u32 arg)
{
    u32 o = cap_disp();
    if (!inited || H->state != UCAM_ST_RUN || H->format != UCAM_FMT_MJPEG || pend || !o) return UCAM_E_STATE;
    if (!arg) { if (cw_obj == o) { p_poke8(o + 0x140, 1); cw_obj = 0; } return 0; }
    u32 x = (arg & 0xffu) * 8, y = (arg >> 8 & 0xffu) * 8, w = (arg >> 16 & 0xffu) * 8, h = (arg >> 24) * 8;
    if (!w || !h) return UCAM_E_CFG;
    p_poke32(o + 0x138, x | y << 16); p_poke32(o + 0x13c, w | h << 16); p_poke8(o + 0x140, 0);
    cw_obj = o;
    return 0;
}
static void capwin_off(void) { if (cw_obj) { p_poke8(cw_obj + 0x140, 1); cw_obj = 0; } }
/* b38: stall record + self-heal. A 10-min run with no HUD froze after ~197 s (camera alive, encoder feed stops, USB
 * wedges ~2-3 s later), so what the camera looked like is written to the card (a:\UCAMSTAL.TXT, through NOVA's file
 * gate) 1 s into a stall, before the USB link dies; then NOVA tries to re-arm the pipeline step by step and logs each
 * step and whether frames came back. */
static char sl_buf[2048];
static u32 sl_len, sl_seq, heal_stage, heal_t0, heal_t, heal_enc_off;
__attribute__((noinline, minsize)) static void sl_s(const char *t) { while (*t && sl_len < sizeof sl_buf - 1) sl_buf[sl_len++] = *t++; }
__attribute__((noinline, minsize)) static void sl_x(u32 v) { char b[10]; for (int i = 0; i < 8; i++) { u32 d = v >> (28 - 4 * i) & 15u; b[i] = (char)(d < 10 ? '0' + d : 'a' + d - 10); } b[8] = ' '; b[9] = 0; sl_s(b); }
__attribute__((noinline, minsize)) static void sl_words(const char *name, u32 a, u32 n) { sl_s(name); for (u32 i = 0; i < n; i++) sl_x(p_peek32(a + 4 * i)); sl_s("\n"); }
__attribute__((noinline, minsize)) static void sl_flush(void)
{
    if (sl_len > sizeof sl_buf - 700) {                /* keep the newest records: drop the oldest half */
        u32 h = sl_len / 2; while (h < sl_len && sl_buf[h] != '\n') h++;
        for (u32 i = h + 1; i < sl_len; i++) sl_buf[i - h - 1] = sl_buf[i];
        sl_len -= h + 1;
    }
#ifndef UCAM_HOST
    p_file_write("a:\\UCAMSTAL.TXT", sl_buf, sl_len);
#endif
}
__attribute__((noinline, minsize)) static void stall_record(u32 t)
{
    u32 tv = p_peek32(UCAM_FW_DISPOBJ_PTR + 4);
    sl_s("STALL "); sl_x(++sl_seq); sl_s("t "); sl_x(t); sl_s("last frame "); sl_x(lay_done_tick); sl_s("produced "); sl_x(H->produced);
    sl_s("posted "); sl_x(lay_posted); sl_s("base "); sl_x(lay_base); sl_s("synced "); sl_x(lay_synced); sl_s("lay_tick "); sl_x(lay_tick);
    sl_s("rec "); sl_x((u32)p_recording()); sl_s("arena "); sl_x((u32)arena_ok()); sl_s("exp "); sl_x(H->exp); sl_s("changes "); sl_x(H->lay_changes); sl_s("\n");
    sl_words("enc ", UCAM_FW_ENC, 20);
    sl_s("tv obj "); sl_x(tv); if (tv) { sl_x(p_peek32(tv + UCAM_DISP_OTYPE_OFF)); sl_s("\n"); sl_words("tv layer ", tv + 0x20, 12); } else sl_s("\n");
    sl_s("lay_desc "); for (u32 i = 0; i < 8; i++) sl_x(lay_desc[i]); sl_s("\n");
    sl_words("hdmi cfg ", UCAM_FW_HDMI_CFG, 12);
    sl_words("hdmi mgr ", UCAM_FW_HDMI_MGR, 8);
    sl_s("hpd byte "); sl_x(p_peek8(UCAM_FW_HDMI_HPD)); sl_s("hpd site "); sl_x(p_peek32(UCAM_HPD_SITE)); sl_s("fmt site "); sl_x(p_peek32(UCAM_FMT_SITE)); sl_s("\n");
    sl_words("cond ", UCAM_FW_CONDFLAGS, 4);
    sl_words("vfmt ", UCAM_FW_VFMT_CFG, 8);
    sl_words("alloc11 ", UCAM_FW_ALLOC11, 14);
    sl_words("cbtab ", UCAM_FW_CBTAB, 5);
    sl_flush();
}
static int tv_type3(void) { u32 tv = p_peek32(UCAM_FW_DISPOBJ_PTR + 4); return tv && p_peek32(tv + UCAM_DISP_OTYPE_OFF) == 3; }
__attribute__((noinline, minsize)) static void heal_step(u32 t)                       /* escalating re-arm while no frame arrives */
{
    if (heal_stage == 0) {                             /* 1: forget the job bookkeeping, post again at once */
        heal_stage = 1; heal_t = t; lay_synced = 0; lay_last_y = 0; lay_tick = t - 1000u;
        sl_s("heal 1 (resync + repost) "); sl_x(t); sl_s("\n"); sl_flush();
    } else if (heal_stage == 1 && t - heal_t >= 1500u) {   /* 2: encoder off, on again 300 ms later */
        heal_stage = 2; heal_t = t; heal_enc_off = 1;
        p_call(UCAM_FW_ENC_ONOFF | 1u, 0, 0, 0, 0);
        sl_s("heal 2 (encoder off/on) "); sl_x(t); sl_words("enc ", UCAM_FW_ENC, 12);
    } else if (heal_stage == 2 && heal_enc_off && t - heal_t >= 300u) {
        heal_enc_off = 0; p_call(UCAM_FW_ENC_ONOFF | 1u, 1, 0, 0, 0); lay_synced = 0; lay_tick = t - 1000u;
        sl_s("encoder on "); sl_x(t); sl_words("enc ", UCAM_FW_ENC, 12); sl_flush();
    } else if (heal_stage == 2 && t - heal_t >= 2500u) {   /* 3: re-assert the virtual cable */
        heal_stage = 3; heal_t = t;
        if (att_on) {
            p_poke8(UCAM_FW_HDMI_HPD, 1);
            hpd_force(1); fmt_force(1);   /* re-patch if a site was reverted. The "patched" flags are left alone: clearing them
                                             here made the stop skip the restore, so both patches stayed in the firmware */
        }
        if (tvc_on) tvc_raise();
        lay_synced = 0; lay_tick = t - 1000u;
        sl_s("heal 3 (cable re-asserted) "); sl_x(t); sl_s("hpd site "); sl_x(p_peek32(UCAM_HPD_SITE)); sl_s("fmt site "); sl_x(p_peek32(UCAM_FMT_SITE)); sl_s("\n"); sl_flush();
    }
}
void ucam_poll(void)
{
    ucam_ui_on = ucam_state() == UCAM_ST_RUN;
    if (!inited) return;
    H->heartbeat++; H->now = p_ticks();
    if (H->state == UCAM_ST_RUN) osd_diag();
    if (H->state == UCAM_ST_STOPPING && p_ticks() - stop_tick >= UCAM_STOP_MS) finish_stop();
    if (a11_restore_pending && H->state == UCAM_ST_OFF) a11_restore();
    if (pend && H->state == UCAM_ST_RUN) {         /* v4: wait for the HD TV layer, then start the capture on it */
        u32 tv = p_peek32(UCAM_FW_DISPOBJ_PTR + 4), t = p_ticks(), want = SZ_W[pend_code] | (u32)SZ_H[pend_code] << 16;
        int ready = tv && p_peek32(tv + 0x14) == want && p_peek32(tv + UCAM_DISP_OTYPE_OFF) == 3 && p_peek32(tv + 0x20 + 0x1c) != 0;
        diag();
        if (ready && t - pend_tick >= UCAM_VFMT_SETTLE_MS) {
            pend = 0; H->state = UCAM_ST_OFF;
            if ((pend_flags & UCAM_F2_TVCOND) && p_peek32(UCAM_FW_CONDFLAGS + 8) != 1) tvc_raise();
            int r = (pend_flags & UCAM_F2_LAYERJPEG) ? lay_start(pend_code, pend_budget, pend_user_budget)
                                                     : start_now(pend_code, pend_flags & 0xffu, pend_budget);
            if (r == UCAM_E_BUSY && (pend_flags & UCAM_F2_LAYERJPEG) && t - pend_tick < 2u * UCAM_VFMT_TIMEOUT_MS) {
                pend = 1; H->state = UCAM_ST_RUN;  /* att7: encoder still owned by a just-stopped classic stream: retry */
            } else if (r) { tvc_clear(); vf_revert(); H->state = UCAM_ST_OFF; H->last_err = (u32)r; }
        } else if (t - pend_tick >= (att_on ? 2u * UCAM_VFMT_TIMEOUT_MS : UCAM_VFMT_TIMEOUT_MS)) {
            pend = 0; vf_revert(); H->state = UCAM_ST_OFF; H->last_err = (u32)UCAM_E_VFMT;
        }
    }
    else if (H->format == UCAM_FMT_MJPEG && H->state == UCAM_ST_RUN) {
        u32 f = p_peek32(UCAM_FW_ENC + 0x44), t = p_ticks();
        { u32 rc = (u32)p_recording(); if (rc != rec_prev) { rec_prev = rc; rec_change_tick = t; } }
        if (lay_on) lay_post(0);
        if (lay_on && heal_t0 && lay_done_tick - heal_t0 < 0x80000000u && lay_done_tick != heal_t0) {   /* frames are back */
            sl_s("resumed "); sl_x(lay_done_tick); sl_s("after stage "); sl_x(heal_stage); sl_s("\n"); sl_flush();
            heal_t0 = 0; heal_stage = 0; heal_enc_off = 0;
        }
        if (lay_on && heal_t0) heal_step(t);
        if (lay_on && st_armed && t - lay_done_tick >= 1000u && !p_recording() && t - rec_change_tick >= UCAM_REC_GUARD_MS
            && tv_type3()) {                       /* att9 / b38: no frame for 1 s in plain live view: record + heal */
            stall_record(t); heal_t0 = lay_done_tick; heal_stage = 0; heal_step(t);
            st_armed = 0; H->st_count++; H->st_tick = t; H->st_posted = lay_posted;
            for (u32 i = 0; i < 8; i++) H->st_desc[i] = lay_desc[i];
            H->st_enc[0] = p_peek32(UCAM_FW_ENC); H->st_enc[1] = p_peek32(UCAM_FW_ENC + 4);
            H->st_enc[2] = p_peek32(UCAM_FW_ENC + 0x24); H->st_enc[3] = p_peek32(UCAM_FW_ENC + 0x44);
        }
        if (tvc_on && p_peek32(UCAM_FW_CONDFLAGS + 8) != 1 && t - tvc_tick >= 2000u && arena_ok() && !p_recording())
            tvc_raise();                           /* a recompute dropped it: raise it again (never while recording) */
        if (lay_on) {                              /* host keep-alive (only once the PC has written it) */
            u32 ha = H->host_alive;
            if (ha != lay_ha) { lay_ha = ha; lay_ha_tick = t; }
            else if (ha && t - lay_ha_tick >= UCAM_HOST_MS) { ucam_stop(); H->last_err = (u32)UCAM_E_HOSTGONE; return; }
        }
        if (tvc_on) H->cap_xy = tvc_count | p_peek32(UCAM_FW_CONDFLAGS + 8) << 16;  /* diag: raises | flag (cap_xy unused here) */                    /* v6: submit the next TV-layer frame when the encoder is free */
        H->fw_frames = f; diag();
        if (f != stall_fw) { stall_fw = f; stall_tick = t; }
        else if (t - stall_tick >= UCAM_STALL_MS && H->last_err == 0) H->last_err = (u32)UCAM_E_STALL;  /* host falls back */
    }
    if (H->state == UCAM_ST_RUN && !lay_on && (mem_lost || ((H->format == UCAM_FMT_MJPEG) && (!arena_ok() || p_recording())))) { mem_lost = 0; ucam_stop(); H->last_err = (u32)UCAM_E_MEM; }
    u32 q = H->cmd_seq;
    if (q != H->cmd_ack) {
        int r = UCAM_E_CFG; u32 arg = H->cmd_arg;
        switch (H->cmd) {
        case UCAM_CMD_START_MJPEG:   /* bits 0..3 size, 4..7 UCAM_F_*, 8..24 budget, 25..31 UCAM_F2_* >> 17 */
            r = ucam_start_mjpeg((int)((arg & 0xffu) | (arg >> 17 & 0x7f00u)), arg >> 8 & 0x1ffffu); break;
        case UCAM_CMD_STOP:        r = ucam_stop(); break;   /* b25: START_RAW / CAPWIN (MONW experiments) refused (E_CFG) */
        }
        H->cmd_ret = (u32)r; dmb(); H->cmd_ack = q;
    }
}
/* NOVA menu: produced frames (host-visible counter) and the last error */
u32 ucam_frames(void) { return inited ? H->produced : 0; }
int ucam_last_err(void) { return inited ? (int)H->last_err : 0; }
