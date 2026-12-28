/* NOVA on the camera (firmware v1.2): platform layer, key hook, task, entry point.
 * Image layout: entry at the first byte (Thumb). Linked at NOVA_BASE; loaded by the SD monitor or as GX80LDR.BIN. */
#include "gx80.h"
#include "menu.h"
#include "feat.h"
#include "gx80_state.h"
#include "native.h"
#include "theme2.h"
#include "hud.h"
#include "disp.h"                                   /* night 4: display ownership */
#include "usbcam.h"
#include "can.h"
#include "fwid.h"                                  /* port13: firmware identity (v1.2 / v1.3 builds) */
#include "g9ports.h"
#include "snap.h"   /* G9P */
#include "s9menu.h"                                 /* S9: */
#include "boot.h"
#include "i18n.h"
#include "unhook.h"                                /* b18: warm-restart journal + unhook */
int ovl_init(void); void ovl_tick(u32 now); void ovl_menu(int open); void ovl_band_claim(void); int ovl_ready(void);
void pages_init(void);
#define OSD0 0x0564cd00u
#define OSD1 0x059d0d00u
#define OSD_STRIDE 5120
#define BAND_H 48
#define KEY_SITE 0x1651da
#define FW_REDRAW 0x002bd114u                  /* night 4: UI redraw request (menu handler tail), used at the hand-back */
#define KEY_SCAN 0x164f82
typedef struct { u32 magic, version, task_id, loops, frames, keys_seen, hook_ok, heartbeat, open, last_draw_ms, last_present_ms, err, raw_keys, scans, t_draw, t_present, t_flush, bands_sent, front, raw_keys_boot, card_reads, bands_kept; } nova_state;
#define S nova_S                           /* one unambiguous symbol name for the PC tools */
static nova_state S;                       /* also read by the PC tools through the symbol file */
nova_state *const nova_state_ptr = &S;
#ifdef NOVA_PAYLOAD
const u32 nova_is_payload = 1;
#else
const u32 nova_is_payload = 0;
#endif
#define MAGIC 0x41564f4eu                  /* 'NOVA' */
typedef struct { u32 magic, stage, t_entry, t_task, t_lv, t_init, t_running, t_ready, polls, why, skipped, safe, flags; } nova_boot_t;
nova_boot_t nova_boot;                     /* start-up stage + timestamps (ms, sys_ticks); read by emu.py and the PC tools */
int nova_boot_stage(void) { return (int)nova_boot.stage; }

/* ---- libc bits the compiler may call ---- */
void *memcpy(void *d, const void *s, unsigned n) { u8 *a = d; const u8 *b = s; if ((((u32)a | (u32)b) & 3) == 0) { u32 *x = d; const u32 *y = s; while (n >= 4) { *x++ = *y++; n -= 4; } a = (u8 *)x; b = (const u8 *)y; } while (n--) *a++ = *b++; return d; }
void *memset(void *d, int c, unsigned n) { u8 *a = d; while (n--) *a++ = (u8)c; return d; }
void *p_memcpy(void *d, const void *s, u32 n) { return memcpy(d, s, n); }
void *p_memset(void *d, int c, u32 n) { return memset(d, c, n); }
u32 p_ticks(void) { return sys_ticks(); }
u32 p_peek32(u32 a) { return *(volatile u32 *)a; } u16 p_peek16(u32 a) { return *(volatile u16 *)a; } u8 p_peek8(u32 a) { return *(volatile u8 *)a; }
/* b18: warm-restart journal (unhook.h). Every write into the firmware image ranges that survive the power switch is
 * noted with the original bytes BEFORE it is made; the next dispatcher / entry puts them back (fw.c only writes it). */
static int nj_on;                                                         /* journal started by this instance (nova_entry) */
static void nj_note(u32 a, const u8 *b, u32 n, int code)
{
    if (!nj_on || n == 0 || n > 8) return;
    if (!uh_persistent(a)) {                     /* b20: elsewhere in firmware RAM only a pointer INTO NOVA is journalled (stale
                                                    after a restart: theme loader entries, live mode descriptor, callbacks) */
        u32 v = n == 4 ? (u32)b[0] | (u32)b[1] << 8 | (u32)b[2] << 16 | (u32)b[3] << 24 : 0;
        if (n != 4 || (a & 3) || a < 0x01000000u || a >= 0x08000000u) return;
        if (code != 3) { if (!uh_nova_ptr_site(a, v)) return; code = 2; }
    }
    volatile nj_hdr *j = (volatile nj_hdr *)NJ_AT; u32 st = irq_lock();
    for (u32 i = j->n; i-- > 0; ) { volatile nj_ent *e = &j->e[i];
        /* a write inside the newest entry that covers it only changes what NOVA's bytes are there. This used to need the
         * same address AND length, which a byte never has once it was coalesced into an 8-byte entry below: every film
         * change (feat.c fam_from_look, 5 x 0x13e bytes) added ~290 entries and the journal was full at the fourth */
        if (a >= e->addr && a + n <= e->addr + e->len) { for (u32 k = 0; k < n; k++) e->mine[a - e->addr + k] = b[k]; irq_restore(st); return; }
        if (a < e->addr + e->len && e->addr < a + n) break;               /* overlaps an older entry: new entry (replayed first) */
    }
    if (j->n) { volatile nj_ent *e = &j->e[j->n - 1];                     /* coalesce sequential small writes (byte-wise tables) */
        if (!code && !e->code && e->addr + e->len == a && e->len + n <= 8) { for (u32 k = 0; k < n; k++) { e->orig[e->len + k] = ((volatile u8 *)a)[k]; e->mine[e->len + k] = b[k]; } e->len = (u8)(e->len + n); irq_restore(st); return; } }
    if (j->n >= NJ_CAP - (code ? 0 : 48)) { j->overflow++; irq_restore(st); return; }   /* the last 48 entries are kept for code patches */
    volatile nj_ent *e = &j->e[j->n];
    e->addr = a; e->len = (u8)n; e->code = (u8)code; for (u32 k = 0; k < 8; k++) { e->orig[k] = k < n ? ((volatile u8 *)a)[k] : 0; e->mine[k] = k < n ? b[k] : 0; }
    j->n++; irq_restore(st);
}
/* b20: a poke that is journalled wherever it goes in firmware RAM (fixed tables NOVA owns while active: the theme) */
void p_poke32_j(u32 a, u32 v) { if (nj_on) { u8 b[4] = {(u8)v, (u8)(v >> 8), (u8)(v >> 16), (u8)(v >> 24)}; nj_note(a, b, 4, 3); } *(volatile u32 *)a = v; }
void p_poke32(u32 a, u32 v) { if (nj_on) { u8 b[4] = {(u8)v, (u8)(v >> 8), (u8)(v >> 16), (u8)(v >> 24)}; nj_note(a, b, 4, 0); } *(volatile u32 *)a = v; }
void p_poke16(u32 a, u16 v) { if (nj_on) { u8 b[2] = {(u8)v, (u8)(v >> 8)}; nj_note(a, b, 2, 0); } *(volatile u16 *)a = v; }
void p_poke8(u32 a, u8 v) { if (nj_on) nj_note(a, &v, 1, 0); *(volatile u8 *)a = v; }
/* Code patches. The firmware runs on four cores and its own I-cache flush (0x434250) only covers the calling core, so:
 * a 4-byte patch is written as one store when aligned (two halfword stores otherwise), the caller keeps every patch inside one 64-byte
 * cache line, and the instruction caches of all cores are invalidated with the inner-shareable operation. */
extern void nv_store32(u32 addr, u32 value); extern void nv_icache_all(void);
void p_code_patch(u32 addr, const u8 *b, u32 n)
{
    nj_note(addr, b, n, 1);                                               /* b18: journal first (warm restart) */
    u32 irq = irq_lock();
    if (n == 4 && !(addr & 3)) nv_store32(addr, (u32)b[0] | (u32)b[1] << 8 | (u32)b[2] << 16 | (u32)b[3] << 24);
    else if (n == 4 && !(addr & 1)) { ((volatile u16 *)addr)[1] = (u16)(b[2] | b[3] << 8); ((volatile u16 *)addr)[0] = (u16)(b[0] | b[1] << 8); }   /* no unaligned access: alignment faults may be enabled */
    else for (u32 i = 0; i < n; i++) ((volatile u8 *)addr)[i] = b[i];
    irq_restore(irq);
    dcache_clean((void *)(addr & ~0x3fu), 0x80); nv_icache_all();
}
u32 p_call(u32 fn, u32 a, u32 b, u32 c, u32 d) { return ((u32 (*)(u32, u32, u32, u32))fn)(a, b, c, d); }
void p_log(const char *s) { (void)s; }
/* b20: no NOVA file access while the camera records, or for FS_QUIET_MS after a recording ended (the camera closes /
 * recovers the movie then; a NOVA fs call blocked inside the file system on the camera, dumps/b4_hw/stack_e34.bin).
 * All file I/O runs in NOVA's own task (never in the key / touch / GUI hooks). */
#define FS_QUIET_MS 2000u
static u32 fs_rec_seen; static int fs_rec_was;
/* b20 (A.4): card out -> in with the camera on reset the camera. No NOVA file access while no card is in, nor for
 * CARD_SETTLE_MS after one was inserted (the camera remounts, the loader starts the dispatcher, which now leaves a running
 * NOVA alone); a stream NOVA had open on the old card is dropped without touching the stale handle. */
#define CARD_SETTLE_MS 4000u
static fs_file g_stream; static int g_stream_open;
static u32 fs_card_back; static int fs_card_was = 1; volatile u32 nova_card_events;
int nova_fs_ok(void)
{
    u32 now = sys_ticks(); int rec = st_recording(), card = st_card_present();
    if (rec || fs_rec_was) { fs_rec_seen = now ? now : 1; }
    fs_rec_was = rec;
    if (!card) { if (fs_card_was) { g_stream_open = 0; nova_card_events++; } fs_card_was = 0; return 0; }
    if (!fs_card_was) { fs_card_was = 1; fs_card_back = now ? now : 1; nova_card_events++; }
    if (fs_card_back && now - fs_card_back < CARD_SETTLE_MS) return 0;
    return !rec && (!fs_rec_seen || now - fs_rec_seen >= FS_QUIET_MS);
}
int p_file_read(const char *path, void *dst, u32 max)
{
    if (!nova_fs_ok()) return -1;
    fs_file f; if (fs_open(&f, path, 2, 0)) return -1;
    int n = fs_read(&f, dst, max); fs_close(&f); return n;
}
int p_file_write(const char *path, const void *src, u32 len)
{
    if (!nova_fs_ok()) return -1;
    S.heartbeat = 0; disp_alive();
    fs_file f; if (fs_open(&f, path, 1, 1)) return -1;
    int n = fs_write(&f, src, len); fs_close(&f); S.heartbeat = 0; return n;
}
int p_file_remove(const char *path) { if (!nova_fs_ok()) return -1; return ((int (*)(const char *))(0x2da8a6u | 1))(path) == 0 ? 0 : -1; }   /* fs_remove (map/system-api.md 4.3) */
int p_fopen(const char *path) { if (!nova_fs_ok()) return -1; if (g_stream_open) { fs_close(&g_stream); g_stream_open = 0; } if (fs_open(&g_stream, path, 2, 0)) return -1; g_stream_open = 1; return 0; }
int p_file_write_all(const char *path, const void *src, u32 len)          /* b29b: fs_write is not guaranteed to take
                                                                             * the whole buffer; 2048-byte steps keep every call
                                                                             * inside one cluster and never look like a dead task */
{
    if (!nova_fs_ok()) return -1;
    S.heartbeat = 0; disp_alive();
    fs_file f; if (fs_open(&f, path, 1, 1)) return -1;
    u32 off = 0;
    while (off < len) { u32 want = len - off > 2048 ? 2048 : len - off;
        int n = fs_write(&f, (const u8 *)src + off, want); if (n <= 0) break; off += (u32)n; S.heartbeat = 0; disp_alive(); }
    fs_close(&f); S.heartbeat = 0; return (int)off;
}
int p_fread(void *dst, u32 len) { S.heartbeat = 0; disp_alive(); S.card_reads++; return g_stream_open ? fs_read(&g_stream, dst, len) : -1; }   /* long reads must not look like a dead task to the key hook */
void p_fclose(void) { if (g_stream_open) { fs_close(&g_stream); g_stream_open = 0; } }
/* fs_seek 0x317902: s64 (fs_file *, int unused, s64 off, int whence) -> new position, or r0 0x8000000d (map/system-api.md 4.2) */
int p_fseek(u32 off)
{
    if (!g_stream_open) return -1;
    long long r = ((long long (*)(fs_file *, int, long long, int))(0x317902u | 1))(&g_stream, 0, (long long)off, 0);
    return (u32)r == off && (u32)((unsigned long long)r >> 32) == 0 ? 0 : -1;
}
/* b25: size of the open stream (fs_seek to the end, whence 2, then back to 0); -1 = unknown */
int p_fsize(void)
{
    if (!g_stream_open) return -1;
    long long (*sk)(fs_file *, int, long long, int) = (long long (*)(fs_file *, int, long long, int))(0x317902u | 1);
    long long r = sk(&g_stream, 0, 0, 2);
    if ((u32)((unsigned long long)r >> 32) != 0 || (u32)r >= 0x80000000u) return -1;
    if (p_fseek(0)) return -1;
    return (int)(u32)r;
}
/* firmware variable pool 3 (map/system-api.md 2.2; owner: postboot2's movie/playback engine, 0x48400 bytes, about
 * 0x47d50 free in live view): ref_mpl 0x33c68 {wtskid, fmplsz, fblksz}, pget_mpl 0x2ea1c (never blocks), rel_mpl
 * 0x2f244. NOVA leases only while its menu is open, never while recording, and only if 128 KiB stay free after it. */
#define LEASE_MAX 4
static void *lease_ps[LEASE_MAX]; static u32 lease_ns[LEASE_MAX];
volatile u32 nova_lease_stats[4];                                         /* granted, refused, released, last fblksz */
void *p_lease(u32 size)
{
    u32 r[3] = {0, 0, 0}; void *p = 0; int s = -1;
    for (int i = 0; i < LEASE_MAX; i++) if (!lease_ps[i]) { s = i; break; }
    if (s < 0 || st_recording()) { nova_lease_stats[1]++; return 0; }
    if (p_call(0x33c68u | 1, 3, (u32)r, 0, 0) != 0) { nova_lease_stats[1]++; return 0; }
    nova_lease_stats[3] = r[2];
    if (r[2] < size + 0x8000u) { nova_lease_stats[1]++; return 0; }
    if (p_call(0x2ea1cu | 1, 3, size, (u32)&p, 0) != 0 || !p) { nova_lease_stats[1]++; return 0; }
    lease_ps[s] = p; lease_ns[s] = size; nova_lease_stats[0]++; return p;
}
void p_unlease(void *p)
{
    if (!p) return;
    for (int i = 0; i < LEASE_MAX; i++) if (lease_ps[i] == p) {
        p_call(0x2f244u | 1, 3, (u32)p, 0, 0);
        lease_ps[i] = 0; lease_ns[i] = 0; nova_lease_stats[2]++;
        return;
    }
}
static void lease_forget(void) { for (int i = 0; i < LEASE_MAX; i++) { lease_ps[i] = 0; lease_ns[i] = 0; } }     /* warm restart: the kernel re-created the pools */
#ifdef NOVA_TEST
int p_screenshot(void)                       /* slim: developer tool, TEST build only */
{
    static u32 seq; static char name[20] = "a:\\NOVA0000.BMP"; static u8 row[720 * 3 + 54];
    seq++; name[7] = '0' + (seq / 1000) % 10; name[8] = '0' + (seq / 100) % 10; name[9] = '0' + (seq / 10) % 10; name[10] = '0' + seq % 10;
    fs_file f; if (fs_open(&f, name, 1, 1)) return -1;
    u8 *h = row; p_memset(h, 0, 54); h[0] = 'B'; h[1] = 'M'; u32 sz = 54 + 720 * 480 * 3;
    h[2] = (u8)sz; h[3] = (u8)(sz >> 8); h[4] = (u8)(sz >> 16); h[10] = 54; h[14] = 40; h[18] = 720 & 255; h[19] = 720 >> 8; h[22] = 480 & 255; h[23] = 480 >> 8; h[26] = 1; h[28] = 24;
    if (fs_write(&f, h, 54) != 54) { fs_close(&f); return -1; }
    for (int y = 479; y >= 0; y--) {                                     /* BMP is bottom-up, BGR */
        const u32 *s = (const u32 *)(OSD0 + (u32)y * OSD_STRIDE);
        for (int x = 0; x < 720; x++) { u32 v = s[x]; row[3 * x] = (u8)(v >> 8); row[3 * x + 1] = (u8)(v >> 16); row[3 * x + 2] = (u8)(v >> 24); }
        S.heartbeat = 0;
        if (fs_write(&f, row, 720 * 3) != 720 * 3) { fs_close(&f); return -1; }
    }
    fs_close(&f); return (int)seq;
}
#endif

/* ---- keys: runs inside the firmware's key task right after every scan (about 100 times per second) ---- */
extern void key_tramp(void);
#define QN 32
static volatile u32 q_keys[QN]; static volatile u32 q_head, q_tail;
static void q_push(u32 k) { if (q_head - q_tail < QN) { q_keys[q_head % QN] = k; q_head++; } }
static u32 prev_raw, hold_scans, replay_bits, replay_scans, wait_release, rep_scans, combo_fired;
static volatile u32 inject_mask;
static volatile u32 bd_bits, bd_scans;                /* a short key press for the camera while NOVA is open */
volatile u32 nova_block_flip;
void p_key_inject(u32 m) { inject_mask = m; }
static const u32 COMBO_KEY[3] = { K_MENU, K_DISP, K_FN1 };
#define HOLD_SCANS 55                      /* about 0.55 s */
void key_after(u32 *ks)
{
    u32 raw = ks[0]; S.scans++; S.raw_keys = raw; S.keys_seen |= raw;
    if (nova_boot.stage < NB_RUNNING || nova_boot.stage >= NB_SKIPPED) return;   /* slim: not up yet (or skipped): stay out of the way */
    if (++S.heartbeat > 150) { S.open = 0; wait_release = 0; hold_scans = 0; replay_scans = 0; nova_block_flip = 0; inject_mask = 0;   /* our task is not running: stay out of the way */
        disp_task_dead(); hud_suspend(1); return; }                                        /* night 4: the GUI task gives the screen back at its next swap; the HUD erases our pixels */
    g9_fnx_key_filter(ks, g9_fn_hold_mask); raw = ks[0];   /* G9P: map/g9-ports.md §0.1 (operation lock, key pulses, hold release) */
    u32 ck = COMBO_KEY[cfg.open_combo > 2 ? 0 : cfg.open_combo];
    if (S.open) {
        u32 pressed = raw & ~prev_raw;
        if (pressed) { q_push(pressed); rep_scans = 0; }
        else if (raw & (K_UP | K_DOWN | K_LEFT | K_RIGHT)) { if (++rep_scans > 40 && (rep_scans % 9) == 0) q_push(raw & (K_UP | K_DOWN | K_LEFT | K_RIGHT)); }
        else rep_scans = 0;
        { int d = *(volatile i16 *)((u8 *)ks + 0x26) + *(volatile i16 *)((u8 *)ks + 0x2a);                 /* dials scroll the menu and are hidden from the camera */
          if (d) q_push(menu_compact() ? (d < 0 ? K_RIGHT : K_LEFT) : (d < 0 ? K_DOWN : K_UP));   /* peek: the dial changes the value (Synchro Scan etc.) */
          *(volatile i16 *)((u8 *)ks + 0x26) = 0; *(volatile i16 *)((u8 *)ks + 0x2a) = 0; }
        prev_raw = raw; ks[0] = 0; ks[1] = 0;                           /* the camera sees no buttons while the menu is open */
        replay_scans = 0; hold_scans = 0; combo_fired = 0;              /* natm2: a replay still pending from before NOVA opened is stale: it must
                                                                           never reach the camera later (it confirmed the next S9 hand-over screen) */
        if (bd_scans) { bd_scans--; ks[0] = bd_bits; ks[1] = bd_bits; }   /* except the ones NOVA presses itself (camera menu as backdrop) */
        wait_release = 1; return;
    }
    if (wait_release) { if (raw) { prev_raw = raw; ks[0] = 0; ks[1] = 0; return; } wait_release = 0; }
    /* natm2: S9 hand-over to a firmware screen: the buttons are the screen's, unmodified and at once. The "hold MENU" combo
     * logic below used to hide MENU/SET while held and replay it for 8 scans after release; the rest of that replay survived
     * the return to the S9 menu (the S.open path never counted it down) and was injected into the NEXT firmware screen
     * ~100-160 ms after it opened, confirming it (map/natmenu-fix.md §8). */
    if (s9_native_active()) { hold_scans = 0; combo_fired = 0; replay_scans = 0; if (inject_mask) { ks[0] |= inject_mask; ks[1] |= inject_mask; } prev_raw = raw; return; }
    snap_key_filter(ks); raw = ks[0];
    /* S9: with the S9 menu on, a press of MENU on the recording screen (app 1; playback app id not mapped yet) opens NOVA's S9 menu instead of the
     * camera's (the firmware never sees the press); not during a hand-over to a firmware screen (MENU/SET is its SET) */
    /* build 3: when the open combo is "Hold MENU", MENU is decided on release instead: short = S9 menu, held = NOVA's own
     * (M-Film) menu as before (0x80000001); with another combo key a MENU press opens the S9 menu at once */
    if (s9_enabled && ck != K_MENU && !s9_native_active() && (raw & ~prev_raw & K_MENU)) { int app = st_ui_app();
        if (app == 1) { S.open = 1; q_push(0x80000000u); wait_release = 1; prev_raw = raw; ks[0] = 0; ks[1] = 0; return; } }
    /* hold the combo key to open; a short press is replayed to the camera afterwards */
    if (raw & ck) {
        if (!combo_fired) { hold_scans++; ks[0] &= ~ck; ks[1] &= ~ck;
            if (hold_scans >= HOLD_SCANS) { combo_fired = 1; hold_scans = 0; S.open = 1; q_push(s9_enabled && ck == K_MENU ? 0x80000001u : 0x80000000u); wait_release = 1; ks[0] = 0; ks[1] = 0; } }   /* S9: held MENU = NOVA's own menu */
        else { ks[0] &= ~ck; ks[1] &= ~ck; }
    } else {
        if (hold_scans && !combo_fired && s9_enabled && ck == K_MENU && !s9_native_active() && st_ui_app() == 1) { hold_scans = 0; S.open = 1; q_push(0x80000000u); prev_raw = raw; return; }   /* S9: short MENU on the recording screen = S9 menu */
        if (hold_scans && !combo_fired) { replay_bits = ck; replay_scans = 8; }
        hold_scans = 0; combo_fired = 0;
    }
    if (replay_scans) { replay_scans--; ks[0] |= replay_bits; ks[1] |= replay_bits; }
    if (inject_mask) { ks[0] |= inject_mask; ks[1] |= inject_mask; }      /* intervalometer and friends */
    prev_raw = raw;
}
static int install_key_hook(void)
{
    u16 *p = (u16 *)KEY_SITE;
    if ((p[0] & 0xf800) != 0xf000 || (p[1] & 0xd000) != 0xd000) return 0;      /* must be a bl */
    u32 dst = (u32)&key_tramp & ~1u, off = dst - (KEY_SITE + 4);
    u32 s = (off >> 24) & 1, i1 = (off >> 23) & 1, i2 = (off >> 22) & 1; u8 b[4];
    u16 h1 = (u16)(0xf000 | (s << 10) | ((off >> 12) & 0x3ff));
    u16 h2 = (u16)(0xd000 | (((~(i1 ^ s)) & 1) << 13) | (((~(i2 ^ s)) & 1) << 11) | ((off >> 1) & 0x7ff));
    b[0] = (u8)h1; b[1] = (u8)(h1 >> 8); b[2] = (u8)h2; b[3] = (u8)(h2 >> 8); p_code_patch(KEY_SITE, b, 4);
    return 1;
}

u32 nova_raw_keys(void) { return S.raw_keys; }
/* ---- the firmware's UI present (postboot1 0x966d08) belongs to the HUD compositor (hud.c): holding it while the menu
 * is up is hud_hold(); p_block_flip stays as the thin wrapper the rest of NOVA calls ---- */
/* build 2 menu diagnostics (read by live/nova.py through the symbol nova_diag; layout documented in TESTPLAN.md) */
typedef struct { u32 t; u16 code, arg; } diag_ev;
typedef struct { u32 magic, opens, closes, first_ms_last, first_ms_max, quiet_waits, quiet_ms_max, quiet_timeouts, renders, render_ms_max,
                 bd_menu, bd_half, close_hold_ms_last, holds_on, holds_off, ev_n; diag_ev ev[32]; } nova_diag_t;
nova_diag_t nova_diag;
enum { EV_OPEN = 1, EV_FIRST_FRAME, EV_HOLD_ON, EV_HOLD_OFF, EV_BD_MENU, EV_BD_HALF, EV_APP, EV_CLOSE, EV_CLEARED, EV_CLOSE_END, EV_PEEK, EV_QUIET_TIMEOUT };
static void diag(int code, int arg) { diag_ev *e = &nova_diag.ev[nova_diag.ev_n & 31]; e->t = sys_ticks(); e->code = (u16)code; e->arg = (u16)arg; nova_diag.ev_n++; nova_diag.magic = 0x47414944u; }
static void sleep_ms(u32 ms);
/* night 4: p_block_flip / present_quiet (hold the firmware's present, render gate) are gone: the menu owns the screen
 * through disp.c (swap funnel frozen, overlay planes masked, hand-back at a complete firmware frame). */
/* ---- image-processing push hook: lets features edit the register image right before it is written to hardware ---- */
extern void ip_tramp(void); static int ip_hooked; volatile u32 nova_ip_calls, nova_ip_types;
void feat_ip_edit(u8 *image, u32 type);
void ip_edit(u8 *image, u32 type) { nova_ip_calls++; nova_ip_types |= 1u << (type & 31); if (image) feat_ip_edit(image, type); }
int p_ip_hook(int on)
{
    static const u8 ORIG[4] = {0x10, 0xf0, 0xef, 0xfb};                 /* bl 0xf7024 */
    if (on && !ip_hooked) {
        if (p_peek16(0xe6842) != 0xf010 || p_peek16(0xe6844) != 0xfbef) return 0;       /* bl 0xf7024 (the site is not 4-byte aligned: read it as halfwords) */
        u32 dst = (u32)&ip_tramp & ~1u, off = dst - (0xe6842 + 4);
        u32 s = (off >> 24) & 1, i1 = (off >> 23) & 1, i2 = (off >> 22) & 1; u8 b[4];
        u16 h1 = (u16)(0xf000 | (s << 10) | ((off >> 12) & 0x3ff)), h2 = (u16)(0xd000 | (((~(i1 ^ s)) & 1) << 13) | (((~(i2 ^ s)) & 1) << 11) | ((off >> 1) & 0x7ff));
        b[0] = (u8)h1; b[1] = (u8)(h1 >> 8); b[2] = (u8)h2; b[3] = (u8)(h2 >> 8); p_code_patch(0xe6842, b, 4); ip_hooked = 1;
    } else if (!on && ip_hooked) { p_code_patch(0xe6842, ORIG, 4); ip_hooked = 0; }
    return ip_hooked;
}
u32 p_ip_calls(void) { return nova_ip_calls; }
int p_arena_free(void) { return p_peek32(0x03c5b1f4) == 0x18 && !st_recording(); }      /* current memory mode (what memmode_get 0x2b6fca returns) == live view in recording mode */
/* ---- native UI integration (native.c): calls in the UI task, Cinelike in the camera's own menu, an Fn button for NOVA ---- */
int p_ui_call(u32 fn, u32 a0, u32 a1, u32 a2, u32 a3) { if (ui_hook_enable() < 0) return -1; return ui_call(fn, a0, a1, a2, a3); }
/* Reset the firmware's auto-sleep / LCD power-save timers on NOVA input: the UI loop's own call (0x000a35e4 -> 0x00345b80)
 * is bypassed while S.open. Firmware 1.2 addresses and bytes, like the rest of the tree (mkv13 rewrites them for 1.3).
 * Still built for 1.3 only: that is the only firmware it was tried on. */
static void p_psave_poke(u32 now)
{
#if NOVA_FW == 13
    static u32 psave_t;
    static int psave_t_ok;
    if (psave_t_ok && (u32)(now - psave_t) < 500u) return;
    if (p_peek32(0x000a35e4u) != 0xfaccf2a2u || p_peek32(0x00345b80u) != 0x4e8ab570u) return;   /* bl 0x345b80 | push {r4-r6,lr}; ldr r6, [pc, #0x228] */
    if (p_ui_call(0x00345b80u | 1u, 0, 0, 0, 0) > 0) { psave_t = now; psave_t_ok = 1; }
#else
    (void)now;
#endif
}
static void sleep_ms(u32 ms) { S.heartbeat = 0; disp_alive(); dly_tsk(ms ? ms : 1); }   /* also declared above p_block_flip */
int p_cinelike(int on)
{
    if (on) { if (ui_hook_enable() < 0) return -1; return cinelike_enable() < 0 ? -2 : 1; }
    if (cinelike_active()) { int t = cinelike_disable(0); (void)t; (void)sleep_ms; }
    return 0;
}
/* slim: "Open NOVA" is a NOVA Fn function now (g9menu.c, UI task): only flags NOVA's task */
void nova_request_open(void) { if (!S.open) { S.open = 1; q_push(0x80000000u); } }
/* ---- touch: the panel record (0x01fc3bcc, 640x480 space) is produced in task 14; while NOVA is open the firmware never
 * hears about touches and NOVA gets them instead ---- */
extern void touch_tramp(void); static int touch_hooked, touch_hold;
int touch_after(int r)
{
    volatile const st_touch_t *t = ST_TOUCH_REC;
    static int fw_down;                                                  /* the camera has seen a press and not yet its release */
    int mine = S.open;
    if (fw_down || (!mine && !touch_hold)) { if (r) fw_down = (t->st == 1 || t->st == 3); return r; }      /* a touch that began before the menu opened ends in the camera */
    if (r) { u32 st = t->st, x = (u32)t->x + ((u32)t->x >> 3), y = t->y;
        if (mine) q_push(0x40000000u | (st & 3) << 24 | (x & 0xfff) << 12 | (y & 0xfff));
        touch_hold = (st == 1 || st == 3);                              /* keep hiding until the finger is lifted */
    }
    return 0;
}
int p_touch_enable(int on)
{
    static const u8 ORIG[4] = {0xed, 0xf1, 0x75, 0xfe};                 /* bl 0x3700f6 */
    if (on && !touch_hooked) {
        if (p_peek32(0x182408) != 0xfe75f1edu) return -1;
        u32 dst = (u32)&touch_tramp & ~1u, off = dst - (0x182408 + 4);
        u32 s = (off >> 24) & 1, i1 = (off >> 23) & 1, i2 = (off >> 22) & 1; u8 b[4];
        u16 h1 = (u16)(0xf000 | (s << 10) | ((off >> 12) & 0x3ff)), h2 = (u16)(0xd000 | (((~(i1 ^ s)) & 1) << 13) | (((~(i2 ^ s)) & 1) << 11) | ((off >> 1) & 0x7ff));
        b[0] = (u8)h1; b[1] = (u8)(h1 >> 8); b[2] = (u8)h2; b[3] = (u8)(h2 >> 8); p_code_patch(0x182408, b, 4); touch_hooked = 1;
    } else if (!on && touch_hooked) { p_code_patch(0x182408, ORIG, 4); touch_hooked = 0; touch_hold = 0; }
    return touch_hooked;
}
/* camera-menu theme (theme2.c): level 0 stock, 1 colours, 2 + images, 3 + black background, 4 + typeface, 5 + S9 row layout */
int p_theme(int level)
{
    static const u32 F[6] = {0, T2_F_PALETTE | T2_F_COLOURS, T2_F_PALETTE | T2_F_COLOURS | T2_F_IMAGES, T2_F_PALETTE | T2_F_COLOURS | T2_F_IMAGES | T2_F_BLACKBG, T2_DEFAULT, T2_ALL};
    if (level < 0 || level > 5) level = 0;
    if (theme2_flags() == F[level]) return level;
    theme2_restore();
    for (int i = 0; i < 50 && theme2_font_state() > 0; i++) sleep_ms(20);   /* the typeface comes off in the UI task: wait for it, or the next apply refuses (-5) */
    if (!level) return 0;
    return theme2_apply(F[level]) < 0 ? -1 : level;
}
/* ---- shooting state for NOVA's info bar ---- */
int p_plain_shooting(void) { return st_ui_app() == 1 && st_ui_screen() == 0x1001; }      /* the menu-level byte keeps its last value: not usable (seen on camera) */
int p_recording(void) { return st_recording(); }
int p_battery_bars(void) { return st_battery_bars(); }
void p_state_text(int what, char *d)
{
    d[0] = 0;
    switch (what) {
    case 0: { int m = st_mode(); d[0] = m == ST_MODE_P ? 'P' : m == ST_MODE_A ? 'A' : m == ST_MODE_S ? 'S' : m == ST_MODE_M ? 'M' : '-'; d[1] = 0; break; }
    case 1: st_fmt_shutter(d, st_tv_apex256()); break;
    case 2: st_fmt_aperture(d, st_av_apex256()); break;
    case 3: st_fmt_ev_thirds(d, st_ec_thirds()); break;
    case 4: if (st_recording()) st_fmt_hms(d, st_rec_seconds()); else { char *p = st_putu(d, (st_u32)st_shots_left()); *p = 0; } break;
    case 5: { st_rtc_t t; st_rtc_get(&t); char *p = d; int hh = ((u8 *)&t)[4], mm = ((u8 *)&t)[5]; (void)hh; (void)mm; *p = 0; break; }
    }
}
u32 p_rtc_ymd(void)
{
    st_rtc_t t; st_rtc_get(&t);
    if (t.year >= 2000 && t.year <= 2099 && t.mon >= 1 && t.mon <= 12 && t.day >= 1 && t.day <= 31)
        return (u32)t.year * 10000u + (u32)t.mon * 100u + (u32)t.day;
    return 20261215u;
}
/* ---- screen ---- */
static u32 band[SCR_W * BAND_H] __attribute__((aligned(64)));   /* 138 KiB: the menu's band buffer; lent to HUD sprites while the menu is closed (ovl.c) */
u32 *nova_band(u32 *len) { *len = sizeof band; return band; }
void *p_scratch(u32 *len) { ovl_band_claim(); *len = sizeof band; return band; }
static __attribute__((noinline)) void osd_flush(u32 fb, int y0, int h) { for (int y = y0; y < y0 + h; y++) dcache_clean((void *)(fb + (u32)y * OSD_STRIDE), SCR_W * 4); }
/* the buffer the LCD shows now (map/ui-osd-drawing.md): 0 if the firmware structures do not look as expected */
static u32 osd_front(void)
{
    u32 scr = p_peek32(0x3dc3058 + 0x2c); if (scr < 0x01000000u || scr >= 0x08000000u || (scr & 3)) return 0;
    u32 f = (p_peek16(scr + 0xe) == 1 ? p_peek32(scr + 0x10) : p_peek32(scr + 0x14)) & ~0x10000000u;
    return (f == OSD0 || f == OSD1) ? f : 0;
}
static u32 band_hash[SCR_H / BAND_H + 1], hash_front; static int hash_valid, cn_retry_pending;
/* one menu frame, band by band (night 4). While NOVA owns the screen (disp_own) the swap funnel is frozen: the buffer F
 * on the scan-out is never a GPU target and never leaves the scan-out, so NOVA writes only F, only the bands that changed.
 * Without the display hooks (refused on this firmware) the old fallback: write both buffers every time. */
static void render(void)
{
    u32 tr0 = sys_ticks();
    u32 front = disp_front(), t0, td = 0, tp = 0, tf = 0, sent = 0;
    if (!front && disp_installed()) return;                              /* not owned (open refused / being handed back): draw nothing */
    ovl_band_claim();
    if (!front || front != hash_front) hash_valid = 0;
    extern int menu_prewarm(void) __attribute__((weak));
    extern int menu_skip_hash(void) __attribute__((weak));
    int dirty = hash_valid ? menu_dirty_top() : 0, bands_kept = 0;       /* b31: rows above this still hold the last frame */
    int skip_hash = front && menu_skip_hash && menu_skip_hash();         /* shelf glide: bands always change, skip 311K-pixel FNV-1a */
    if (!dirty && menu_prewarm && menu_prewarm()) {                      /* warm Chinese string/glyph cache offscreen so front updates all at once */
        for (int y0 = 0; y0 < SCR_H; y0 += BAND_H) { g_band(band, y0, BAND_H); menu_draw(); }
    }
    for (int y0 = 0, i = 0; y0 < SCR_H; y0 += BAND_H, i++) {
        if (y0 + BAND_H <= dirty) { bands_kept++; continue; }            /* nothing there changed: keep the pixels, and band_hash[i] keeps describing them */
        t0 = sys_ticks();
        g_band(band, y0, BAND_H);
        menu_draw();
        if (skip_hash && i > 0) {
            td += sys_ticks() - t0;
            band_hash[i] = 0;
        } else {
            u32 hs = front ? g_band_hash() : 0; td += sys_ticks() - t0;
            if (front && hash_valid && band_hash[i] == hs) continue;
            band_hash[i] = hs;
        }
        if (front) { disp_alive(); if (disp_front() != front) { hash_valid = 0; return; } }   /* handed back meanwhile (dead-man / watchdog): stop writing at once */
        sent++; t0 = sys_ticks();
        if (front) g_present((u32 *)front, 0, OSD_STRIDE, 0); else g_present((u32 *)OSD0, (u32 *)OSD1, OSD_STRIDE, 0);
        tp += sys_ticks() - t0; t0 = sys_ticks();
        if (front) osd_flush(front, y0, BAND_H); else { osd_flush(OSD0, y0, BAND_H); osd_flush(OSD1, y0, BAND_H); }
        tf += sys_ticks() - t0;
    }
    hash_front = front; hash_valid = front != 0;
    nova_diag.renders++; { u32 d = sys_ticks() - tr0; if (d > nova_diag.render_ms_max) nova_diag.render_ms_max = d; }
    S.frames++; S.t_draw = td; S.t_present = tp; S.t_flush = tf; S.bands_sent = sent; S.front = front; S.bands_kept = bands_kept;
    extern int cn_take_io_miss(void) __attribute__((weak));
    if (cn_take_io_miss && cn_take_io_miss()) cn_retry_pending = 1;
    extern void cn_frame_end(void) __attribute__((weak));
    if (cn_frame_end) cn_frame_end();
}

static int file_load(const char *path, u8 *dst, u32 max)
{
    fs_file f; if (fs_open(&f, path, 2, 0)) return -1;
    u32 total = 0; while (total < max) { u32 want = max - total > 0x40000 ? 0x40000 : max - total; int n = fs_read(&f, dst + total, want); if (n <= 0) break; total += (u32)n; S.heartbeat = 0; disp_alive(); if ((u32)n < want) break; }
    fs_close(&f); return (int)total;
}
/* ---- USB mailbox (same protocol as the SD monitor, so live/mon.py and memtool.py keep working when NOVA runs alone) ---- */
typedef struct { u32 req, done, cmd, a[4], ret; } mailbox;
#define MB ((volatile mailbox *)0x3f180)
int nova_standalone;                       /* set when NOVA is the GX80LDR.BIN payload itself: it then owns the mailbox */
static void mailbox_service(void)
{
    if (!nova_standalone || MB->req == MB->done) return;
    u32 r = 0xffffffff;
    switch (MB->cmd) {
#ifdef NOVA_TEST          /* majorton23: calling any address and loading a file to any address are for the developer's build only */
    case 1: r = ((u32 (*)(u32, u32, u32, u32))MB->a[0])(MB->a[1], MB->a[2], MB->a[3], 0); break;      /* call */
    case 5: r = (u32)file_load((const char *)MB->a[0], (u8 *)MB->a[1], MB->a[2]); break;              /* load a file */
#endif
    default: break;
    }
    MB->ret = r; MB->done = MB->req;
}
/* ---- start-up (slim phase 2, map/nova-slim-plan.md §C) ----
 * nova_entry runs in the loader's context (media task, right after the card mounts, possibly long before the UI is up):
 * it only clears BSS, copies .data, and creates NOVA's task. Everything else happens in the task once the firmware is up:
 *   1. wait until the camera is ready: UI app 1 (shooting screen), live-view memory mode 0x18, postboot1 resident (the swap
 *      funnel site 0x964408 holds its original bytes or our own branch), all of it stable for READY_STABLE_MS;
 *      DISP. held at any time during this wait = safe start (NOVA stays out, as when it is held at the entry);
 *   2. crash-loop breaker: a:\NOVA.RUN says "starting" if the previous start never reached "ready" -> this start is
 *      skipped (no hook, no patch, no setting applied; "skipped" is written so the next start runs normally);
 *   3. "starting" written, settings loaded (NOVA.CFG), key hook (original bytes checked) and features applied;
 *   4. "ready" written UP_SETTLE_MS after the bring-up finished with the HUD composing (b19; was READY_CONFIRM_MS = 10 s,
 *      so a normal power-off in between made the next start a false skip); stage READY still follows after 10 s.
 * The PC mailbox is served from the first moment (payload build), so a camera that never reaches step 1 stays reachable. */
#define READY_STABLE_MS 150
#define READY_CONFIRM_MS 10000
#define UP_SETTLE_MS     2000              /* b19: NOVA.RUN "ready" this long after the bring-up (features applied), once the HUD composed a frame */
#define UP_SETTLE_MAX_MS 5000              /* ... or this long after the bring-up without a composed frame */
static const char RUN_PATH[] = "a:\\NOVA.RUN";
static int boot_marker(void)               /* 1 = the previous start did not reach "ready", 2 = the previous start was skipped */
{
    char b[16]; int n = p_file_read(RUN_PATH, b, sizeof b - 1); if (n < 7) return 0;
    if (b[0] == 's' && b[1] == 'k' && b[2] == 'i' && b[3] == 'p') return 2;
    return n >= 8 && b[0] == 's' && b[1] == 't' && b[2] == 'a' && b[3] == 'r' && b[4] == 't' && b[5] == 'i' && b[6] == 'n' && b[7] == 'g';
}
static void boot_mark(const char *w) { int n = 0; while (w[n]) n++; p_file_write(RUN_PATH, w, (u32)n); }
static int fw_ready(void)
{
    if (st_ui_app() != 1 || p_peek32(0x03c5b1f4) != 0x18) return 0;
    u32 sw = p_peek32(0x964408);           /* postboot1 present: the funnel's original bytes, or our b.w after a warm restart */
    return sw == 0xb5704a40u || (sw & 0xd000f800u) == 0x9000f000u;   /* b18: B.W (T4) identity bits only: J1/J2 (hw2 bits 13/11) are
                                                                                 offset bits, a backward b.w (S=1, J1=J2=1) reads 0xb8xx */
}
static int key_hook_site_ok(void) { return p_peek32(KEY_SITE) == 0xfed2f7ffu; }   /* bl 0x164f82, original */
int nova_running(void) { return nova_boot.stage >= NB_RUNNING && nova_boot.stage < NB_SKIPPED; }
int feat_boot_chip_pending(void);
static void boot_pump(void) { if (feat_boot_chip_pending()) { ovl_tick(sys_ticks()); boot_led_tick(sys_ticks()); dly_tsk(10); } }   /* fast single-frame pump */
static void nova_bringup(int first)
{
    nova_boot.stage = NB_INIT; nova_boot.t_init = sys_ticks(); boot_led(NB_INIT);
    if (first) { g_init(band); g_band(band, 0, BAND_H); feat_init(); pages_init(); }
    boot_progress(1); boot_pump();                                       /* the start-up chip appears (settings are known now) */
    q_head = q_tail = 0; S.open = 0; S.heartbeat = 0; menu_close();
    nova_block_flip = 0; inject_mask = 0; wait_release = 0; hold_scans = 0; replay_scans = 0; combo_fired = 0;   /* nothing stale after a warm restart */
    hud_suspend(0); hud_recheck(); disp_reset();                        /* night 4: a warm restart never leaves the screen frozen */
    if (!first) { extern void can_lease_forget(void); lease_forget(); can_lease_forget(); }
    if (key_hook_site_ok()) S.hook_ok = (u32)install_key_hook();        /* original bytes checked (also after a warm restart) */
    else if (!first && (p_peek16(KEY_SITE) & 0xf800) == 0xf000) S.hook_ok = 1;   /* our own bl survived a warm restart */
    boot_progress(2);
    nova_boot.stage = NB_RUNNING; nova_boot.t_running = sys_ticks();
    if (first) feat_boot_apply();                                        /* settings from NOVA.CFG (feat.c: what is and is not re-applied) */
    boot_progress(3); boot_led(NB_RUNNING);                             /* done: "NOVA ready" chip, LED on for 0.6 s */
}
static void nova_task(u32 exinf)
{
    int first = (int)exinf;
    nova_boot.stage = NB_WAIT; nova_boot.t_task = sys_ticks(); boot_led(NB_WAIT);
    u32 stable_since = 0, disp_since = 0;
    for (;;) {                                                           /* 1. wait for the firmware */
        S.loops++; S.heartbeat = 0; mailbox_service(); nova_boot.polls++;
        u32 t = sys_ticks();
        S.raw_keys_boot = p_peek32(0x01fc88bc);                          /* safe start: DISP. held for 1 s while NOVA waits */
        if (S.raw_keys_boot & K_DISP) { if (!disp_since) disp_since = t ? t : 1; if (t - disp_since >= 1000) { nova_boot.safe = 1; nova_boot.stage = NB_SAFE; boot_led(NB_SAFE); break; } }
        else disp_since = 0;
        if (fw_ready()) { if (!stable_since) stable_since = t ? t : 1; if (t - stable_since >= READY_STABLE_MS) break; }
        else stable_since = 0;
        boot_led_tick(t); dly_tsk(10);
    }
    nova_boot.t_lv = sys_ticks();
    if (nova_boot.stage != NB_SAFE) {
        int mk = first ? boot_marker() : 0;
        if (mk == 1) {                                                   /* 2. the previous start never got to "ready" */
            boot_mark("skipped\n"); nova_boot.skipped = 1; nova_boot.stage = NB_SKIPPED; boot_led(NB_SKIPPED);
        } else {
            if (first) boot_mark("starting\n");
            nova_bringup(first);                                        /* 3. */
            if (mk == 2) feat_note(tr("NOVA skipped the last start: the one before did not finish"), 9000);
        }
    }
    if (!nova_running()) { for (;;) { S.loops++; S.heartbeat = 0; mailbox_service(); boot_led_tick(sys_ticks()); dly_tsk(50); } }   /* skipped / safe start: PC mailbox only */
    u32 last_draw = 0; int was_open = 0, dirty = 1; int up_marked = 0; u32 up_p0 = hud_get_stats()->presents, up_t0 = sys_ticks();   /* b19: bring-up done (features applied) */
    for (;;) {
        S.loops++; S.heartbeat = 0; mailbox_service(); { extern void step_max(int, u32); u32 tu = sys_ticks(); ucam_poll(); step_max(6, tu); } (void)nova_fs_ok();   /* b20: tracks recording ends for the file gate */          /* USB webcam: host commands, deferred stop (map/webcam.md) */
        u32 now = sys_ticks();
        /* 4. b19: the start counts as good once bring-up is over and the main loop has run UP_SETTLE_MS with the HUD composing
         * (or UP_SETTLE_MAX_MS without it, e.g. a start in playback): a crash-loop can only come from the bring-up (hooks
         * going in), and a normal power-off between RUNNING and the old 10 s READY made every second start a false skip. */
        if (first && !up_marked && now - up_t0 >= UP_SETTLE_MS &&
            (hud_get_stats()->presents != up_p0 || now - up_t0 >= UP_SETTLE_MAX_MS)) { boot_mark("ready\n"); up_marked = 1; }
        if (nova_boot.stage == NB_RUNNING && now - nova_boot.t_running >= READY_CONFIRM_MS) {   /* stage READY (diagnostics) 10 s after RUNNING */
            nova_boot.stage = NB_READY; nova_boot.t_ready = now; boot_led(NB_READY); }
        boot_led_tick(now);
        int had_input = 0, nk = 0;
        while (q_tail != q_head) {
            u32 k = q_keys[q_tail % QN]; q_tail++;
            had_input = 1;
            if (k == 0x80000000u) { menu_open(); dirty = 1; continue; }
            if (k == 0x80000001u) { menu_open_classic(); dirty = 1; continue; }   /* S9: held MENU while the S9 style is on */
            if (k & 0x40000000u) { menu_touch((int)((k >> 12) & 0xfff), (int)(k & 0xfff), (int)((k >> 24) & 3)); dirty = 1; continue; }
            /* b33: one move per frame. Draining the whole queue made a held dial advance the list by several rows in a
             * single frame, and every one of those rows had to be laid out and its glyphs fetched from the card -- the
             * frame then cost three times the SD latency of one row and the motion still stuttered. The keys that are
             * not taken yet stay in the queue (q_tail is given back), so a held dial scrolls at the rate the card can
             * actually feed, one row per frame, instead of jumping and freezing. */
            if (nk) { q_tail--; break; }
            menu_key(k, S.raw_keys); dirty = 1; nk = 1;
        }
        if (had_input) p_psave_poke(now);
        if (s9_native_poll(now)) { menu_open(); S.open = 1; dirty = 1; }   /* S9: a firmware screen opened from the S9 menu has ended */
        if (S.open && !menu_is_open()) { S.open = 0; }                 /* closed from inside the menu */
        if (!S.open && menu_is_open()) menu_close();                  /* the key hook gave the buttons back (e.g. we were frozen in playback): do not leave a dead menu on screen */
        { extern void step_max(int, u32); u32 tt = sys_ticks(); feat_tick(now, menu_is_open()); step_max(7, tt); }
        /* Menu open / close (night 4, map/display-ownership.md §3). The camera menu is no longer opened behind NOVA
         * ("backdrop") and the present is no longer held:
         * open:  disp_own() freezes the swap funnel (the buffer on the scan-out stays there and the GPU never renders into
         *        it again), masks the overlay planes (histogram layer etc.) at the visibility applier, then NOVA draws.
         * close: disp_release(): a full firmware repaint is requested; at the next present the GUI task lets exactly that
         *        swap through (a complete firmware frame), copies it into NOVA's old buffer and restores the visibility.
         * S9 hand-over to a firmware screen: same, released at the first present after the app changed. */
        int app = st_ui_app(); static int last_app = -1;
        if (app != last_app) { diag(EV_APP, app); last_app = app; }
        if (menu_is_open() && !was_open) {
            nova_diag.opens++; diag(EV_OPEN, 0);
            ovl_menu(1); can_lease(1);                                  /* label slots 1..4 from pool 3 while open (refused while recording) */
            if (ovl_init()) { if (disp_own()) diag(EV_HOLD_ON, 0); }
            hash_valid = 0; dirty = 1;
        }
        if (!menu_is_open() && was_open) {                              /* give the screen back */
            nova_diag.closes++; diag(EV_CLOSE, 0); was_open = 0;
            int ho = s9_native_active();
            disp_release(ho ? DISP_REL_HANDOVER : DISP_REL_CLOSE, app);
            if (!ho && disp_owned()) p_ui_call(FW_REDRAW | 1, 0, 0, 0, 0);   /* the firmware repaints its whole screen: its next present is complete */
            ovl_menu(0); can_lease(0); hash_valid = 0; diag(EV_CLEARED, ho);
        }
        disp_poll(now);
        if (menu_is_open()) {
            static int first_done;
            if (!was_open) first_done = 0;
            if (disp_installed() && !disp_front() && disp_own()) { hash_valid = 0; dirty = 1; }   /* re-own (handed back by the dead-man / open refused) */
            if (cn_retry_pending && nova_fs_ok()) { cn_retry_pending = 0; hash_valid = 0; dirty = 1; }   /* transient FS-gate glyph miss: heal once card is free */
            if (dirty || menu_animating() || now - last_draw >= 1000u) {
                { extern void step_max(int, u32); u32 tr = sys_ticks(); menu_tick(now); render(); step_max(0, tr); } last_draw = now; dirty = 0; S.last_draw_ms = sys_ticks() - now;
                if (!first_done) { first_done = 1; u32 d = sys_ticks() - now; nova_diag.first_ms_last = d; if (d > nova_diag.first_ms_max) nova_diag.first_ms_max = d; diag(EV_FIRST_FRAME, d); }
            }
            was_open = 1;
            if (menu_animating()) { int rem = 16 - (int)(sys_ticks() - now); dly_tsk(rem > 1 ? (u32)rem : 1u); }
            else dly_tsk(16);
        } else {
            extern int feat_needs_fast_poll(void);
            if (!disp_owned()) ovl_tick(now);                           /* HUD elements once the screen is the firmware's again */
            { extern void g9g_stat_flush(void); g9g_stat_flush(); }   /* b42: G9STAT.BIN, only when the grain ran and the card is free */
            int fast = p_recording() || s9_native_active() || S.raw_keys || cn_retry_pending || disp_owned()
                    || !up_marked || nova_boot.stage < NB_READY || ucam_state() != UCAM_ST_OFF || feat_needs_fast_poll();
            dly_tsk(fast ? 30u : 80u);
        }
    }
}
/* port13: wrong firmware (fwid.h). Nothing of NOVA is installed; the task only serves the PC mailbox's raw call command
 * (the PC passes absolute addresses for the firmware it sees). Firmware calls: dly_tsk only (0x2e53c, identical in v1.2
 * and v1.3, like acre_tsk 0x2cc70 and sys_ticks 0x325e8 used by nova_entry). No file, no drawing, no LED. */
static void nova_inert_task(u32 exinf)
{
    (void)exinf;
    for (;;) {
        S.loops++;
        if (nova_standalone && MB->req != MB->done) {
            u32 r = 0xfffffffeu;
#ifdef NOVA_TEST
            if (MB->cmd == 1) r = ((u32 (*)(u32, u32, u32, u32))MB->a[0])(MB->a[1], MB->a[2], MB->a[3], 0);
#endif
            MB->ret = r; MB->done = MB->req;
        }
        dly_tsk(50);
    }
}
static u8 nova_stack[0x6000] __attribute__((aligned(8)));   /* b25: 24 KiB (was 32): the deepest use seen on the camera was 7.3 KiB (dumps/b4_hw/stack_e34.bin, file system path); the 8 KiB go to the language block */
static T_CTSK ck;
static int task_alive(void)
{
    if (S.magic != MAGIC || S.task_id - 1 >= 219) return 0;
    const u32 *tcb = (const u32 *)(0x01d004b4 + (S.task_id - 1) * 0x144);
    return tcb[0] == 0x54485244 && (tcb[0xd8 / 4] == (u32)nova_task || tcb[0xd8 / 4] == (u32)nova_inert_task);
}
/* a word inside the loaded file: it reads 'LOAD' only right after the loader (or the PC) copied the file into RAM */
__attribute__((section(".loadmark"), used)) volatile u32 nova_loadmark = 0x44414f4cu;
int nova_unhooked;                         /* b18: sites restored by uh_run() at this entry (-1: a journalled NOVA was alive) */
__attribute__((section(".text.entry"))) int nova_entry(void *arg)
{
    (void)arg;
    int fresh = nova_loadmark == 0x44414f4cu; nova_loadmark = 0;
    if (task_alive()) return 1;                                         /* card re-inserted: the loader copied the file again;
                                                                           live .data / BSS sit outside the file image (nova.ld) */
    if ((*(volatile u32 *)0x01fc88bc) & K_DISP) return -100;            /* safe start: hold DISP. while the card mounts (also checked
                                                                           later, while NOVA waits for the camera: see nova_task) */
    int first = fresh || S.magic != MAGIC;
    int fw = fwid_detect();                                             /* port13: built for NOVA_FW; anything else -> inert */
    /* b18: power-switch restart: RAM (and every patch of the previous NOVA instance) survived, its task did not. Put the
     * firmware back before anything else (unhook.h): with the card dispatcher this already happened before the load;
     * as a direct GX80LDR.BIN payload (or PC load) the loader's copy may already have overwritten the old code that the
     * firmware's tasks still branch into (that window cannot be closed here: use the dispatcher card). */
    int uh = fw == NOVA_FW ? uh_run(fw) : 0;
    if (first) {
        extern u32 __bss_start[], __bss_end[], __data_start[], __data_end[], __data_load[];
        for (u32 *p = __bss_start; p < __bss_end; p++) *p = 0;          /* word-wise: ~0.5 ms */
        for (u32 *p = __data_start, *q = __data_load; p < __data_end; ) *p++ = *q++;
        extern const u32 nova_is_payload; nova_standalone = (int)nova_is_payload;
        if (nova_standalone) { for (volatile u32 *q = (volatile u32 *)0x3f140; q < (volatile u32 *)0x3f1c0; q++) *q = 0; *(volatile u32 *)0x3f140 = 0x4d4f4f44u; }
        S.magic = MAGIC; S.version = 2;
    }
    nova_boot.magic = 0x544f4f42u; nova_boot.stage = NB_ENTRY; nova_boot.t_entry = sys_ticks();
    nova_unhooked = uh;
    nova_boot.flags = (nova_boot.flags & ~0xff00u) | ((u32)fw << 8);
    ck.tskatr = TA_ACT; ck.exinf = (u32)first; ck.task = nova_task; ck.itskpri = 150; ck.stksz = sizeof nova_stack; ck.stk = nova_stack;
    if (fw != NOVA_FW) { nova_boot.stage = NB_WRONGFW; nova_boot.why = 0x46570000u | (u32)fw; ck.task = nova_inert_task; }
    int id = acre_tsk(&ck); S.task_id = (u32)id;
    if (fw == NOVA_FW && id > 0 && id <= 219) {                         /* b18: a new journal, owned by this task */
        volatile nj_hdr *j = (volatile nj_hdr *)NJ_AT;
        j->n = 0; j->overflow = 0; j->gen++; j->tcb = 0x01d004b4u + ((u32)id - 1) * 0x144u; j->task_fn = (u32)nova_task;
        j->inv = ~NJ_MAGIC; j->magic = NJ_MAGIC; nj_on = 1;
    }
    return id;                                                          /* nothing else here: no hook, no file, no patch */
}
