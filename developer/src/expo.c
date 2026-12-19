/* eveexpo.c — NOVA module for three exposure/timing features (GX80 firmware v1.2), pass eveEXPO,
 * findings: map/expo-timing.md.  RAM-only; every patch is verified against its original bytes before anything is
 * written; everything is undone by the *_off() calls or by a power cycle.  Freestanding: no float, no 64-bit division,
 * no unaligned access.
 *
 *   c24_set(C24_*)    4K at 24.000 / 23.976 fps, optionally full sensor width (mode-9 readout).  Call ONLY while not
 *                     recording; afterwards select the quality (qid) and leave/re-enter movie live view so the camera
 *                     rebuilds the readout from the patched tables.
 *   sscan_set(hz_x100) / sscan_off()   Synchro Scan in Creative Video mode: the sensor integration time is replaced by
 *                     1/(hz_x100/100) s while the camera's own Tv equals the anchor value captured at sscan_set().
 *   ecm_set(on, autoiso_only) + ecm_poll()   exposure compensation in M (stills M and Creative Video M).
 */
#include "plat.h"

/* ------------------------------------------------------------------ common */
#define S_BASE        0x01f600c8u        /* settings mirror */
#define D_MODE        0x01f5d410u        /* S2+0x348 recording mode (0x0d = Creative Video, 0x12 = M) */
#define S_TV          (S_BASE + 0x2bc)   /* s16 Tv APEX*256 */
#define S_ISO         (S_BASE + 0x152)   /* u8, 0 = AUTO */
#define S_EC          (S_BASE + 0x2b6)   /* u8 EC index, 15 = 0 EV */
#define FN_EC_SET     0x00366338u        /* EC setter (UI task) */
#define FN_QID_SET    0x0036c134u        /* quality setter (UI task) */

typedef struct { u32 addr; u8 n; u8 code; u8 orig[4]; u8 val[4]; } patch_t;

static int same(u32 a, const u8 *b, u32 n) { u32 i; for (i = 0; i < n; i++) if (p_peek8(a + i) != b[i]) return 0; return 1; }
static void put(const patch_t *p, const u8 *b)
{
    if (p->code) { p_code_patch(p->addr, b, p->n); return; }
    { u32 i; for (i = 0; i < p->n; i++) p_poke8(p->addr + i, b[i]); }
}
static int check_all(const patch_t *t, u32 n, int want_orig)
{ u32 i; for (i = 0; i < n; i++) if (!same(t[i].addr, want_orig ? t[i].orig : t[i].val, t[i].n)) return 0; return 1; }

/* ------------------------------------------------------------------ 1. cinema 24 */
enum { C24_OFF = 0, C24_2400_CROP = 1, C24_2398_FW = 2, C24_2400_FW = 3 };

/* group A: qid 0x27 (4K 100M 24.00p, key 0x8d, encoder entry 19) gets rate code 0 (24p class) -> camera id 0x0b
 * (mode-8 row) instead of 0x0a (mode 7 @29.97).  RAM .data qid record 0x01d792a4 (+0xc). */
/* [video-fix 2] build 5 on the camera: the queued setter ran but S+0x1db did not stay 0x27 (hidden qid not kept).
 * 24.00p is now reached WITHOUT qid 0x27: the accepted qid 0x28 (key 0x79 -> encoder entry 24, NTSC and PAL) stays
 * selected and entry 24 is relabelled to the values of entry 19 (key 0x8d, 24.00p): the two entries differ ONLY in
 * w7 frame-rate code (5 = 23.976 -> 4 = 24.00) and w16 timescale denominator (1001 -> 1000) (RAM .data, CERTAIN by
 * dump). With the sensor retimed to 24.000 (PT8 crop / NEWREC full width) file and sensor agree exactly. */
/* [video-fix 4] relabelling encoder entry 24 alone left key 0x79's engine mode 44 with its other 23.976 per-mode
 * structures (the same mismatch that hung the 4:3 24p open gate in build 6). Instead the engine key table row of key
 * 0x79 (postboot2 0x1037af0 {0x79, 44, 44}) is re-pointed to mode 39 = the firmware's own 4K 24.00p mode (key 0x8d,
 * entry 19, all 13 per-mode structures native; differs from 44 only in rate fields). */
static const patch_t PE24[] = {
    { 0x01037af4, 4, 0, {44,0,0,0}, {39,0,0,0} },
    { 0x01037af8, 4, 0, {44,0,0,0}, {39,0,0,0} },
};
static const patch_t PA[] = {
    { 0x01d792b0, 4, 0, {1,0,0,0}, {0,0,0,0} },
};
/* group T8: retime the mode-8 "23.98" timing record 0x6ba414 to 24.000: frame clocks (VD-1)*H + L at 66 MHz:
 * 3570*770 + 1100 = 2 750 000 -> 24.000000 Hz (stock 3574*770 + 770 = 2 752 750 -> 23.976).  +VD/4 fields of its
 * sub-table 0x6ba2c0 (+0x46, +0x108): 893 -> 892. */
static const patch_t PT8[] = {
    { 0x006ba41e, 2, 0, {0x02,0x03}, {0x4c,0x04} },      /* L  770  -> 1100 */
    { 0x006ba420, 2, 0, {0xf7,0x0d}, {0xf3,0x0d} },      /* VD 3575 -> 3571 */
    { 0x006ba306, 2, 0, {0x7d,0x03}, {0x7c,0x03} },
    { 0x006ba3c8, 2, 0, {0x7d,0x03}, {0x7c,0x03} },
};
/* group FW: full width.  F=0 camera id 0x0b -> 0x0d (code, line 0x2809c0), NTSC group-1 row 14 (id 0x0d) -> new LVM 35
 * delivering 24, LVM 35 = (sensor mode 9, 24, 2398, {3,1}), timing-table row 21 (terminator; row 22 is a second
 * terminator) = (mode 9, 2398, NEWREC).  The pointer word is filled at run time. */
static patch_t PFW[] = {
    { 0x00280a00, 2, 1, {0x0b,0x20},           {0x0d,0x20} },
    { 0x006b5a28, 4, 0, {0x21,0,0,0},          {0x23,0,0,0} },        /* row 14 LVM 33 -> 35 */
    { 0x006b5a2c, 4, 0, {0x1e,0,0,0},          {0x18,0,0,0} },        /* row 14 f12 30 -> 24 */
    { 0x006b5c50, 4, 0, {0xff,0xff,0,0},       {9,0,0,0} },           /* LVM35 sensor mode */
    { 0x006b5cee, 2, 0, {0xff,0xff},           {24,0} },              /* LVM35 nominal fps */
    { 0x006b5d60, 2, 0, {0xff,0xff},           {0x5e,0x09} },         /* LVM35 fps*100 = 2398 */
    { 0x006b5ea4, 4, 0, {0xff,0xff,0,0},       {3,0,0,0} },
    { 0x006b5ea8, 4, 0, {0xff,0xff,0,0},       {1,0,0,0} },
    /* [video-fix] per-LVM sensor drive id table 0x6b5f54 (getter 0x2812b8 -> 0x106156/0x106122): index 35 is 0xffff in
     * stock firmware, so LVM 35 had NO sensor drive id -> the night-4 23.98p full-width clip (P1830547) was garbage.
     * Give LVM 35 the id of the stock mode-9 29.97 LVM 33 (0x40000024, stock 4K Photo): same readout, only VD longer. */
    { 0x006b5fe0, 4, 0, {0xff,0xff,0,0},       {0x24,0,0,0x40} },
    { 0x006ba8d0, 4, 0, {0x0a,0,0,0},          {9,0,0,0} },           /* timing row 21: mode */
    { 0x006ba8d4, 4, 0, {0,0,0,0},             {0x5e,0x09,0,0} },     /* fps*100 2398 */
    { 0x006ba8d8, 4, 0, {0x94,0x97,0x6b,0x00}, {0,0,0,0} },           /* -> NEWREC (filled in c24_set) */
};
#define N(a) (sizeof(a) / sizeof((a)[0]))

static u32 newrec[0x3c / 4];             /* timing record (mode 9, 24p) */
static u32 newsub[0x154 / 4];            /* its sub-table */
static int c24_state;
/* [video-fix] the quality setter runs LATER in the UI task (p_ui_call only queues it). The old c24_poll looked at the
 * qid 150 ms later, found the old value and undid everything -> "the option deselects itself". Now: wait for the queued
 * job to finish, then give the setter 1.5 s to show up in S+0x1db before deciding. */
int ui_wait(int ticket, u32 timeout_ms, u32 *ret, void (*sleep_ms)(u32));     /* native.c */
static int c24_ticket, c24_armed; static u8 c24_want; static u32 c24_t0;
static int c24_reason;                   /* why the last automatic undo happened (C24R_*), read by feat.c */

static void cp_words(u32 *dst, u32 src, u32 bytes) { u32 i; for (i = 0; i < bytes / 4; i++) dst[i] = p_peek32(src + 4 * i); }
static void set16(u32 *base, u32 off, u16 v)                       /* aligned halfword store into a word array */
{ u32 w = base[off >> 2]; if (off & 2) w = (w & 0x0000ffffu) | ((u32)v << 16); else w = (w & 0xffff0000u) | v; base[off >> 2] = w; }
static u16 get16(u32 a) { return p_peek16(a); }

static void build_newrec(int exact24)
{
    static const u16 rate_off[] = { 0x10, 0x1a, 0x1c, 0x1e, 0x2a, 0x34, 0x46, 0x4a, 0xea, 0xf4, 0x100, 0x108 };
    u32 i;
    cp_words(newsub, 0x006ba4b4, 0x154);                 /* mode-9 29.97 sub-table (window fields of mode 9) */
    for (i = 0; i < N(rate_off); i++)                    /* + the 12 rate fields of the mode-8 23.98 sub-table */
        set16(newsub, rate_off[i], get16(0x006ba2c0 + rate_off[i]));
    if (exact24) { set16(newsub, 0x46, 892); set16(newsub, 0x108, 892); }
    cp_words(newrec, 0x006ba75c, 0x3c);                  /* mode-9 29.97 record */
    set16(newrec, 0x08, 770);                            /* H */
    set16(newrec, 0x0a, exact24 ? 1100 : 770);           /* L */
    set16(newrec, 0x0c, exact24 ? 3571 : 3575);          /* VD */
    newrec[0x1c / 4] = (u32)newsub;                      /* sub-table pointer ([14..15]) */
}

static int not_recording_ok(void) { return !p_recording(); }

/* return codes of c24_set (feat.c turns each into its own message) */
#define C24E_REC     -1   /* recording */
#define C24E_PA      -2   /* engine key row of key 0x79 (postboot2 0x1037af4/8) not stock */
#define C24E_PT8     -3   /* mode-8 timing record 0x6ba41e/0x6ba420/0x6ba306/0x6ba3c8 not stock */
#define C24E_PFW     -4   /* full-width tables (id code 0x280a00, row 14, LVM 35, sensor id, timing row 21) not stock */
#define C24E_TERM    -5   /* timing row 22 (0x6ba8dc) is not a terminator */
#define C24E_UI      -6   /* the UI-task call queue is unavailable (quality could not be selected) */
#define C24E_ASPECT  -7   /* full width needs the still Aspect Ratio 16:9 */
#define C24E_QID     -8   /* [video-fix 2] Rec Quality must already be 4K 24p (qid 0x28): a NOVA-queued quality change
                           * did not stick on the camera (build 5), so the user picks 4K 24p in the camera menu */
static int first_bad(const patch_t *t, u32 n) { u32 i; for (i = 0; i < n; i++) if (!same(t[i].addr, t[i].orig, t[i].n)) return (int)i; return -1; }
int c24_bad_index;                       /* index of the first non-stock patch site in the failing group (diagnostics) */
int c24_set(int mode)
{
    u32 i;
    if (!not_recording_ok()) return C24E_REC;
    if ((mode == C24_2398_FW || mode == C24_2400_FW) && (p_peek16(0x01f5d0c8u + 0x34e) & 0xf00) != 0x300u)
        return C24E_ASPECT;              /* the mode-9 capture window follows the still aspect (open-gate.md 2.1) */
    /* restore whatever is active */
    if (c24_state != C24_OFF) {
        if (p_peek8(S_BASE + 0x1db) == 0x27) p_ui_call(FN_QID_SET | 1, 0x28, 0, 0, 0); /* never leave hidden qid 0x27 */
        if (c24_state == C24_2400_CROP || c24_state == C24_2400_FW) {
            for (i = 0; i < N(PE24); i++) put(&PE24[i], PE24[i].orig);
            for (i = 0; i < N(PA); i++) if (!same(PA[i].addr, PA[i].orig, PA[i].n)) put(&PA[i], PA[i].orig);   /* older builds */
        }
        if (c24_state == C24_2400_CROP) for (i = 0; i < N(PT8); i++) put(&PT8[i], PT8[i].orig);
        if (c24_state == C24_2398_FW || c24_state == C24_2400_FW) for (i = N(PFW); i-- > 0;) put(&PFW[i], PFW[i].orig);
        c24_state = C24_OFF;
    }
    c24_ticket = 0; c24_armed = 0;
    if (mode == C24_OFF) return 0;
    if (p_peek8(S_BASE + 0x1db) != 0x28) return C24E_QID;
    if ((c24_bad_index = first_bad(PE24, N(PE24))) >= 0) return C24E_PA;      /* encoder entry 24 not stock */
    if ((c24_bad_index = first_bad(PT8, N(PT8))) >= 0) return C24E_PT8;
    PFW[N(PFW) - 1].val[0] = 0; PFW[N(PFW) - 1].val[1] = 0; PFW[N(PFW) - 1].val[2] = 0; PFW[N(PFW) - 1].val[3] = 0;
    if ((c24_bad_index = first_bad(PFW, N(PFW))) >= 0) return C24E_PFW;
    if (p_peek32(0x006ba8dc) != 0x0a) return C24E_TERM;  /* row 22 must stay a terminator */
    if (mode == C24_2400_CROP) {
        for (i = 0; i < N(PT8); i++) put(&PT8[i], PT8[i].val);
        for (i = 0; i < N(PE24); i++) put(&PE24[i], PE24[i].val);
    } else {
        u32 r;
        build_newrec(mode == C24_2400_FW);
        r = (u32)newrec;
        PFW[N(PFW) - 1].val[0] = (u8)r; PFW[N(PFW) - 1].val[1] = (u8)(r >> 8);
        PFW[N(PFW) - 1].val[2] = (u8)(r >> 16); PFW[N(PFW) - 1].val[3] = (u8)(r >> 24);
        for (i = 1; i < N(PFW); i++) put(&PFW[i], PFW[i].val);   /* data first, the id switch last */
        put(&PFW[0], PFW[0].val);
        if (mode == C24_2400_FW) for (i = 0; i < N(PE24); i++) put(&PE24[i], PE24[i].val);
    }
    c24_state = mode;
    /* select the quality in the UI task: 0x28 = 4K 24p (key 0x79, entry 24; relabelled 24.00 for the 24.00p modes) */
    c24_want = 0x28;                     /* [video-fix 2] every mode keeps the camera's own 4K 24p quality */
    c24_t0 = p_ticks(); c24_reason = 0;
    c24_armed = p_peek8(S_BASE + 0x1db) == c24_want;
    if (!c24_armed) {
        c24_ticket = p_ui_call(FN_QID_SET | 1, c24_want, 0, 0, 0);
        if (c24_ticket <= 0) { c24_ticket = 0; c24_set(C24_OFF); return C24E_UI; }
    }
    return 0;
}
int c24_state_get(void) { return c24_state; }
/* [video-fix 7] in-camera playback keys on ONE byte of the Panasonic maker atom (moov/udta/PANA): after the quality
 * tag `03 'Q23' 1e 00 00 00 32 [XY]` the high nibble of XY is the rate class (7 59.94, 4 29.97, 2 24.00, 1 23.976).
 * Owner test: P1830553 with only XY 0x22 -> 0x12 plays in camera (container still 24/1). The writer of XY was not
 * located, so NOVA fixes its own 24.00p files after the camera has closed them: 3 s after a recording made with a
 * 24.00p mode ends, the last file (last-shot id 0x03e213e0, same DCF path as g9_rating) is scanned in its first 64 KiB
 * (moov is written at the start) and that one byte is rewritten 0x22 -> 0x12 in place (fs_seek + 1-byte fs_write).
 * Only an exact pattern match with XY == 0x22 is written; nothing else in the file changes. */
int g9_rating_dcf_path(char *dst, u32 cap, int folder, const char *suffix5, int file, const char *ext);
u32 g9r_last_shot_id(void);
int g9r_io_open_rw(const char *path); int g9r_io_seek(u32 off); int g9r_io_write(const void *src, u32 len); void g9r_io_close(void);
extern char nova_scratch[];
static int fix_wasrec; static u32 fix_t;
char c24_fixed[40];                       /* last file actually fixed (for the toast) */
char c24_fix_path[40];
/* read n bytes at file offset off of the open p_fopen stream */
static int rd_at(u32 off, u8 *dst, u32 n) { return p_fseek(off) == 0 && p_fread(dst, n) == (int)n ? 0 : -1; }
static u32 be32(const u8 *b) { return (u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3]; }
/* walk ftyp -> moov -> udta -> PANA (moov is at the file start, but the udta/PANA box follows the sample tables, so its
 * offset grows with the clip length: 0x1eed at 12 s, 0x43e1 at 28 s, ~1 MiB at 30 min) and return the offset of the
 * rate byte after `03 'Q' x x 1e 00 00 00 32`; *val = that byte. <0: not found. */
static u32 pana_at;                           /* file offset of the PANA box (its size word) */
static u8 pana_hdr, pana_tag[4];              /* box byte +8 ('H' consumer / 'J' key-0x94) and the 4-byte tag record */
static int find_rate_byte(u32 *val)
{
    u8 h[8]; u32 pos = 0, end;
    if (rd_at(0, h, 8)) return -1;
    pos = be32(h);                                            /* skip ftyp */
    if (rd_at(pos, h, 8) || h[4] != 'm' || h[5] != 'o' || h[6] != 'o' || h[7] != 'v') return -1;
    end = pos + be32(h); pos += 8;
    for (int depth = 0; pos + 8 <= end; ) {
        if (rd_at(pos, h, 8)) return -1;
        u32 sz = be32(h); if (sz < 8) return -1;
        if (h[4] == 'u' && h[5] == 'd' && h[6] == 't' && h[7] == 'a' && depth == 0) { end = pos + sz; pos += 8; depth = 1; continue; }
        if (h[4] == 'P' && h[5] == 'A' && h[6] == 'N' && h[7] == 'A' && depth == 1) {
            u8 *b = (u8 *)nova_scratch; u32 n = sz - 8 < 512 ? sz - 8 : 512;
            if (rd_at(pos + 8, b, n)) return -1;
            /* [video-fix 16] quality tags are 3 chars 'Q..' (QFH, Q23, QSD) or 'M..' (M24, M60 — FHD 60p uses M60, the
             * key-0x94 4:3 24.00p file had no Q tag: dbg -3) */
            /* [video-fix 17] owner file P1840061 (key 0x94): `02 'FB' 1e 00 00 00 32 21` — a length-prefixed tag of any
             * length (1..4 upper-case/digit chars), then 1e 00 00 00 32, then the rate byte */
            /* the tag field is 3 bytes after the length byte, zero-padded ('FB\0'), then 1e 00 00 00 32 <rate> */
            for (u32 i = 0; i + 10 <= n; i++) {
                u32 L = b[i], k, ok = L >= 1 && L <= 3;
                for (k = 1; ok && k <= 3; k++) { u8 c = b[i + k]; ok = k <= L ? ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) : c == 0; }
                if (ok && b[i + 4] == 0x1e && b[i + 5] == 0 && b[i + 6] == 0 && b[i + 7] == 0 && b[i + 8] == 0x32) {
                    *val = b[i + 9]; pana_at = pos; pana_hdr = b[0];
                    for (k = 0; k < 4; k++) pana_tag[k] = b[i + k];
                    return (int)(pos + 8 + i + 9);
                }
            }
            return -3;
        }
        pos += sz;
    }
    return -4;
}
volatile int c24_fix_dbg[8];                  /* for USB reads: last id, tried file numbers' results, final code */
/* b32: post-record repair of clips recorded in a hidden "pro" (LPCM) FHD quality. The camera's muxer writes the audio
 * track's sample table as stsd ('twos'), a 'free' box declared 11 bytes, then N stray bytes that belong to no box, then
 * stts/stsc/stsz/co64 -- and none of the enclosing sizes (stbl, minf, mdia, trak, moov) count those N bytes, so the
 * camera's strict parser refuses the file ("cannot be played"); PC players skip the gap. Fix, in place, only after the
 * exact defect is confirmed (b33): the tables and udta are moved back by N and the top-level 'free' box after moov grows
 * by N (the PANA box's offset table and every box size then match the bytes; mdat does not move). Verified on the PC with dumps/hiddenfhd_b31_clip.MP4
 * (N = 0x28) -> dumps/hiddenfhd_b31_fixed.MP4: box tree consistent, decodes cleanly.
 * Returns 1 fixed, 2 already consistent, 0 not this defect / not ours, <0 error. */
int c24_fix_extra;                                /* set by feat.c while a hidden quality is selected */
/* b35 (hardware b34: the fixer never ran after a battery boot): the trigger no longer depends on NOVA's option. During
 * every recording the quality actually in use (recording selection S2+0x8f5) is sampled; if it is a hidden "pro" FHD id
 * the repair runs after that recording, with that id (frame rate for the tag). */
static int fhd_rec_id;
static int fhd_is_hidden(int q) { q &= 0x7f; return q == 0x2a || q == 0x2b || q == 0x2c || q == 0x2d || q == 0x2e || q == 0x2f || q == 0x34 || q == 0x35; }
volatile int fhd_fix_dbg[6];                      /* last N, files fixed, last result, last moov offset, last stbl offset, already ok */
static u32 rd_be(u32 off) { u8 b[4]; return rd_at(off, b, 4) ? 0xffffffffu : be32(b); }
static int is_type(const u8 *t) { for (int i = 0; i < 4; i++) if (t[i] < 0x20 || t[i] > 0x7e) return 0; return 1; }
static int box_at(u32 off, u32 *sz, u8 *t) { u8 h[8]; if (rd_at(off, h, 8)) return -1; *sz = be32(h); for (int i = 0; i < 4; i++) t[i] = h[4 + i]; return 0; }
static int fix_fhd(void)
{
    u8 t[4]; u32 ft, moov, msz, M_end;
    if (p_fopen(c24_fix_path) != 0) return -2;
    int rc = 0;
    if (box_at(0, &ft, t) || t[0] != 'f' || t[1] != 't' || t[2] != 'y' || t[3] != 'p') goto out;
    moov = ft; if (box_at(moov, &msz, t) || t[0] != 'm' || t[1] != 'o' || t[2] != 'o' || t[3] != 'v') goto out;
    M_end = moov + msz;
    for (u32 tr = moov + 8; tr + 8 <= M_end; ) {                 /* each trak */
        u32 tsz; if (box_at(tr, &tsz, t) || tsz < 8) break;
        if (t[0] == 't' && t[1] == 'r' && t[2] == 'a' && t[3] == 'k') {
            u32 lv[3] = {0, 0, 0}, lvsz[3] = {0, 0, 0}, p = tr + 8, e = tr + tsz; int depth = 0;
            static const char *const NAME[3] = { "mdia", "minf", "stbl" };
            while (depth < 3 && p + 8 <= e) {                      /* trak -> mdia -> minf -> stbl */
                u32 bs; if (box_at(p, &bs, t) || bs < 8) break;
                if (t[0] == (u8)NAME[depth][0] && t[1] == (u8)NAME[depth][1] && t[2] == (u8)NAME[depth][2] && t[3] == (u8)NAME[depth][3]) { lv[depth] = p; lvsz[depth] = bs; e = p + bs; p += 8; depth++; }
                else p += bs;
            }
            if (depth == 3) {                                      /* walk the stbl children */
                u32 q = lv[2] + 8, se = lv[2] + lvsz[2], last_free = 0;
                while (q + 8 <= se + 64) {
                    u32 bs; if (box_at(q, &bs, t)) break;
                    if (is_type(t) && bs >= 8) { if (t[0] == 'f' && t[1] == 'r' && t[2] == 'e' && t[3] == 'e') last_free = q; else last_free = 0;
                        if (q + bs == se) break; q += bs; continue; }
                    /* not a box: the defect only if it directly follows a 'free' box; find the next real box */
                    if (!last_free || q > se) { rc = 0; goto next; }
                    u32 n = 0;
                    for (u32 g = 4; g <= 64; g += 4) { u32 b2; u8 t2[4]; if (box_at(q + g, &b2, t2)) break;
                        if ((t2[0] == 's' && t2[1] == 't' && t2[2] == 't' && t2[3] == 's') || (t2[0] == 's' && t2[1] == 't' && t2[2] == 's' && t2[3] == 'c')) { n = g; break; } }
                    if (!n) { rc = 0; goto next; }
                    /* the children must now end exactly at the declared stbl end + n, and moov at M_end + n */
                    u32 r = q + n, bsz;
                    while (r < se + n) { if (box_at(r, &bsz, t) || !is_type(t) || bsz < 8) break; r += bsz; }
                    if (r != se + n) { rc = 0; goto next; }
                    { u8 t3[4]; u32 b3; if (box_at(M_end + n, &b3, t3) || !is_type(t3)) { rc = 0; goto next; } }
                    /* b33: the muxer's own box sizes AND the offset table in the PANA box (absolute offsets of the
                     * sample tables, read by the camera's player) both describe the file without these N bytes: so
                     * the tables + udta are moved back by N (nothing else moves: the top-level 'free' box after moov
                     * grows by N, mdat and every chunk offset stay). b32's size-only repair broke the PANA offsets. */
                    u32 L = M_end - q;                                 /* bytes from q+n .. M_end+n */
                    u32 tsz2; u8 tt[4]; if (box_at(M_end + n, &tsz2, tt) || tt[0] != 'f' || tt[1] != 'r' || tt[2] != 'e' || tt[3] != 'e' || tsz2 < 8) { rc = 0; goto next; }
                    u32 wl; u8 *w = (u8 *)p_scratch(&wl);
                    if (L > wl || L == 0) { p_fclose(); fhd_fix_dbg[2] = -7; return -7; }
                    for (u32 o = 0; o < L; ) { u32 c = L - o > 0x8000u ? 0x8000u : L - o; if (rd_at(q + n + o, w + o, c)) { p_fclose(); return -2; } o += c; }
                    p_fclose();
                    if (g9r_io_open_rw(c24_fix_path) != 0) return -5;
                    int ok = g9r_io_seek(q) == 0;
                    for (u32 o = 0; ok && o < L; ) { u32 c = L - o > 0x8000u ? 0x8000u : L - o; ok = g9r_io_write(w + o, c) == (int)c; o += c; }
                    { u32 v = tsz2 + n; u8 b[8] = { (u8)(v >> 24), (u8)(v >> 16), (u8)(v >> 8), (u8)v, 'f', 'r', 'e', 'e' };
                      ok = ok && g9r_io_seek(M_end) == 0 && g9r_io_write(b, 8) == 8; }
                    g9r_io_close();
                    fhd_fix_dbg[0] = (int)n; fhd_fix_dbg[3] = (int)moov; fhd_fix_dbg[4] = (int)lv[2];
                    if (ok) fhd_fix_dbg[1]++;
                    return ok ? 1 : -6;
                }
            }
        }
next:   tr += tsz;
    }
    rc = 2;                                                        /* b38: consistent file; the pro PANA header stays as recorded */
out:
    p_fclose();
    if (rc == 2) fhd_fix_dbg[5]++;
    return rc;
}
static int fix_one(void)                      /* c24_fix_path set: 1 fixed, 2 already, 0 not ours, <0 error */
{
    if (p_fopen(c24_fix_path) != 0) return -2;
    u32 v = 0; int at = find_rate_byte(&v); p_fclose();
    if (at < 0) return at;
    /* [video-fix 18] owner's in-place edits on the camera (key-0x94 4:3 files): playable only with ALL of
     *   PANA box +8: 0x4a 'J' -> 0x48 'H'   (consumer clips carry 'H'),
     *   tag record `02 'FB' 00` -> `03 'QSD'` (the 4:3 tag of the playable 30p open-gate clips),
     *   rate byte class 2 -> 1 (0x21 -> 0x11),
     * and nothing else (box +0x4570 left alone). 16:9 consumer files ('H'): only 0x22 -> 0x12 (proven). The 23.976
     * key-0x94 flavour (rate 0x11, 'J', 'FB') gets the same 'H' + 'QSD' rewrite. */
    int key94 = pana_hdr == 0x4a;
    if (!key94) {
        if ((v >> 4) != 2) return (v >> 4) == 1 ? 2 : 0;
        u8 b = (u8)((v & 0x0f) | 0x10);
        if (g9r_io_open_rw(c24_fix_path) != 0) return -5;
        int r = (g9r_io_seek((u32)at) == 0 && g9r_io_write(&b, 1) == 1) ? 1 : -6; g9r_io_close();
        return r;
    }
    if ((v >> 4) != 2 && (v >> 4) != 1) return 0;
    static const u8 qsd[4] = { 3, 'Q', 'S', 'D' };
    u8 h = 0x48, rb = (u8)((v & 0x0f) | 0x10);
    if (g9r_io_open_rw(c24_fix_path) != 0) return -5;
    int r = g9r_io_seek(pana_at + 8) == 0 && g9r_io_write(&h, 1) == 1
         && g9r_io_seek((u32)at - 9) == 0 && g9r_io_write(qsd, 4) == 4
         && g9r_io_seek((u32)at) == 0 && g9r_io_write(&rb, 1) == 1 ? 1 : -6;
    g9r_io_close();
    return r;
}
static int c24_fix_file(void)
{
    char suf[6]; u32 id = g9r_last_shot_id(), i; int res = 0, opened = 0;   /* b20: -2 when no candidate file could be opened */
    /* the last-shot counter may lag/lead the movie number; a new folder starts at file 1 (184_PANA after 183's 9993) */
    static const signed char try_d[] = { -1, 0, 1, -2, 2 };   /* owner: the counter holds the NEXT number after a movie */
    for (i = 0; i < 5; i++) { u8 c = p_peek8(0x00052f20u + i); if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return -1; suf[i] = (char)c; }
    suf[5] = 0; c24_fix_dbg[0] = (int)id;
    for (u32 k = 0; k < sizeof try_d + 2; k++) {
        int folder = (int)(id >> 16), file;
        if (k < sizeof try_d) file = (int)(id & 0xffff) + try_d[k]; else { folder++; file = (int)(k - sizeof try_d) + 1; }
        if (file < 1 || file > 9999 || folder > 999) continue;
        if (g9_rating_dcf_path(c24_fix_path, sizeof c24_fix_path, folder, suf, file, "MP4") < 0) continue;
        int fhd = fhd_rec_id || c24_fix_extra; int r = fhd ? fix_fhd() : fix_one(); if (k < 5) c24_fix_dbg[1 + k] = r; if (fhd) fhd_fix_dbg[2] = r; if (r != -2) opened = 1;
        if (r == 1) { res = 1; for (u32 j = 0; j < sizeof c24_fixed; j++) c24_fixed[j] = c24_fix_path[j]; }
        else if ((r == -5 || r == -6) && res != 1) res = r;
    }
    return res == 0 && !opened ? -2 : res;
}
/* NOVA's slow loop: returns 0 nothing, 1 fixed, 2 already 0x12, <0 failure (-1 path, -2 open, -3/-4 no marker, -5/-6 write) */
int p_plain_shooting(void);
/* b20 (hardware freeze, dumps/b4_hw/stack_e34.bin): NOVA's task was blocked inside the firmware's file system (fs_read
 * 0x317888 called from c24_fix_file) while the camera was recovering a recording it had stopped itself (card too slow)
 * and switching to playback; the 5 s fallback sweep had run 196 times, every open failing (-2). Rules now:
 *  - only after a recording that ended normally: the recording flag dropped AND the camera is back on its plain shooting
 *    screen (UI app 1, screen 0x1001) and has stayed there FIX_SETTLE_MS -- never in playback, on a warning/error screen,
 *    or during the mode change; leaving the shooting screen ends the attempt;
 *  - a bounded burst (at most FIX_TRIES opens, 0.5 s apart), stopped by FIX_OPEN_FAILS consecutive open failures;
 *  - no periodic sweep any more; after FIX_BAD_BURSTS bursts without success the fixer is off until the next start. */
#define FIX_SETTLE_MS  200u      /* v18: wait for nova_fs_ok() (FS_QUIET_MS=2000ms) before counting tries/open_fails;
                                  * once the file gate opens AND the camera has been on plain shooting for FIX_SETTLE_MS,
                                  * rewrite immediately without burning open_fails against the 2s quiet gate. */
#define FIX_TRIES      6
#define FIX_OPEN_FAILS 3
#define FIX_BAD_BURSTS 3
int c24_fix_off;
int c24_fix_poll(void)
{
    static u32 active_until, settle_from, next_try; static int pending, tries, open_fails, fixed_once, bad_bursts;
    u32 now = p_ticks();
    extern int og_is24c(void);
    extern int og_is24c23(void);
    extern int nova_fs_ok(void);
    int on = c24_state == C24_2400_CROP || c24_state == C24_2400_FW || og_is24c() || og_is24c23() || c24_fix_extra;   /* + open gate via key 0x94; b32: + hidden FHD repair */
    if (on) active_until = now + 120000u;
    if (c24_fix_off) return 0;
    if (p_recording()) { int q = p_peek8(0x01f5d0c8u + 0x8f5); if (!fix_wasrec) fhd_rec_id = 0; if (fhd_is_hidden(q)) fhd_rec_id = q; fix_wasrec = 1; fix_t = now; pending = 0; return 0; }
    if (fix_wasrec) { fix_wasrec = 0; if (on || fhd_rec_id || (int)(active_until - now) > 0) { pending = 1; settle_from = 0; tries = 0; open_fails = 0; fixed_once = 0; } }
    if (!pending) return 0;
    if (!p_plain_shooting()) { settle_from = 0; if (now - fix_t > 30000u) pending = 0; return 0; }   /* playback / warning screen / mode change */
    if (!settle_from) { settle_from = now ? now : 1; next_try = now + FIX_SETTLE_MS; return 0; }
    if ((int)(next_try - now) > 0) return 0;
    if (!nova_fs_ok()) return 0;                               /* wait for FS_QUIET_MS gate; do not burn tries/open_fails */
    int r = c24_fix_file(); c24_fix_dbg[6] = r; c24_fix_dbg[7]++; tries++;
    next_try = now + (r == 1 ? 1000u : 500u);
    open_fails = r == -2 ? open_fails + 1 : 0;
    int end = 0;
    if (r == 1) { fixed_once = 1; bad_bursts = 0; return 1; }  /* toast now, re-check in 1 s */
    if (r == 2 && fixed_once) end = 1;                         /* still fixed after the close: done */
    else if (r == -5 || r == -6) end = 2;                      /* write refused */
    else if (open_fails >= FIX_OPEN_FAILS) end = 3;            /* repeated real open failures after gate opened */
    else if (tries >= FIX_TRIES) end = 4;                      /* burst done (e.g. file already playable), do not trip c24_fix_off */
    if (end) { pending = 0; if ((end == 2 || end == 3) && !fixed_once && ++bad_bursts >= FIX_BAD_BURSTS) c24_fix_off = 1; if (end == 1) bad_bursts = 0; }
    return end == 2 ? r : 0;
}
/* [video-fix 3] the full-width sensor set alone (no aspect check, no quality change, c24_state untouched) for the
 * 24p open gate (opengate.c). on: 1 apply (exact24: 24.000 NEWREC), 0 restore. <0: refused, nothing written. */
/* [video-fix 19] FULL SENSOR HEIGHT (experimental, open gate variant D): the readout geometry descriptors of sensor
 * modes 1 (full stills readout, fast line 770 clocks) and 9 (4K Photo) are identical except the total height (3534 vs
 * 2768 rows; descriptors 0x6b8d44 / 0x6ba450, CERTAIN dump compare) — same format tag 0x2104, same line length. So
 * the 24p readout (LVM 35 + timing row 21) is given sensor mode 1 instead of 9: the capture-window builder then sees
 * the full 4644x3506 effective area and the 4:3 request gives the full 4592x3448 window -> resizer -> 3328x2496.
 * The timing record stays the movie-class mode-9 record (VD 3575/3571 at 23.976/24.000: 3534 rows read in 41.2 ms of
 * the 41.7 ms frame, 41 lines blanking — tight, GUESS). The record's sub-table window fields are extrapolated from
 * modes 7 (h 2366) and 9 (h 2720) to h = 3472 (all fields linear in h in the two modes): +0x6 18, +0xc 3472,
 * +0x24 256, +0x106/+0x13c 868, +0x10e 2, +0x110 874, +0x112 3154 (GUESS). Unknown: whether the sensor delivers rows
 * beyond its mode-9 window when only the TG/FE are told so (the sensor drive id stays 0x40000024): if not, the
 * extra rows come out black/garbage — RAM only, no damage. */
int c24_full;                                     /* set by opengate.c before c24_fw_raw(1, ..) */
static void full_height_patch(void)
{
    /* [video-fix 22] h 3472 -> 3488: the 4:3 capture window ends at readout row 30 + 3448 = 3478 > 3472 */
    set16(newsub, 0x06, 18); set16(newsub, 0x0c, 3488); set16(newsub, 0x24, 244);
    set16(newsub, 0x106, 872); set16(newsub, 0x13c, 872); set16(newsub, 0x10e, 2);
    set16(newsub, 0x110, 878); set16(newsub, 0x112, 3166);
}
int c24_fw_raw(int on, int exact24)
{
    u32 i, r;
    if (!on) { for (i = N(PFW); i-- > 0;) put(&PFW[i], PFW[i].orig); return 0; }
    if (c24_state != C24_OFF) return -9;
    if (p_recording()) return C24E_REC;
    PFW[N(PFW) - 1].val[0] = 0; PFW[N(PFW) - 1].val[1] = 0; PFW[N(PFW) - 1].val[2] = 0; PFW[N(PFW) - 1].val[3] = 0;
    if ((c24_bad_index = first_bad(PFW, N(PFW))) >= 0) return C24E_PFW;
    if (p_peek32(0x006ba8dc) != 0x0a) return C24E_TERM;
    build_newrec(exact24);
    if (c24_full == 1) full_height_patch();
    r = (u32)newrec;
    PFW[N(PFW) - 1].val[0] = (u8)r; PFW[N(PFW) - 1].val[1] = (u8)(r >> 8); PFW[N(PFW) - 1].val[2] = (u8)(r >> 16); PFW[N(PFW) - 1].val[3] = (u8)(r >> 24);
    for (i = 1; i < N(PFW); i++) put(&PFW[i], PFW[i].val);
    if (c24_full) {                                   /* LVM 35 and timing row 21: sensor mode 9 -> 1 (D) / 4 (E) */
        static const u8 m[4] = { 1, 0, 0, 0 };
        p_code_patch(0x006b5c50, m, 4); p_code_patch(0x006ba8d0, m, 4);
    }
    put(&PFW[0], PFW[0].val);
    return 0;
}
int c24_is_full(void) { return p_peek32(0x006ba8d0) == 1 && p_peek32(0x006b5c50) == 1; }
int c24_reason_get(void) { int r = c24_reason; c24_reason = 0; return r; }
/* call from NOVA's slow loop: if the user picks another quality while a C24 mode is active, undo (prevents e.g.
 * 4K 30p being recorded from a 24 fps readout under C24_*_FW, which re-points the shared id-0x0d row) */
#define C24R_USER     1   /* the user picked another quality: undone */
#define C24R_REJECTED 2   /* the camera did not take the quality (setter ran, S+0x1db still differs after 1.5 s) */
#define C24R_STUCK    3   /* the queued setter never ran within 10 s */
void c24_poll(void)
{
    u8 q;
    if (c24_state == C24_OFF || p_recording()) return;
    q = p_peek8(S_BASE + 0x1db);
    if (!c24_armed) {                                   /* still waiting for our own quality change */
        if (q == c24_want) { c24_armed = 1; c24_ticket = 0; return; }
        if (c24_ticket > 0) {
            int w = ui_wait(c24_ticket, 0, 0, 0);       /* 0 done, -1 pending, -3 slot reused (= done long ago) */
            if (w == -1) { if (p_ticks() - c24_t0 > 10000u) { c24_set(C24_OFF); c24_reason = C24R_STUCK; } return; }
            c24_ticket = 0; c24_t0 = p_ticks();          /* setter finished: start the 1.5 s grace now */
            return;
        }
        if (p_ticks() - c24_t0 > 1500u) { c24_set(C24_OFF); c24_reason = C24R_REJECTED; }
        return;
    }
    if (q != c24_want) { c24_set(C24_OFF); c24_reason = C24R_USER; }
}

/* ------------------------------------------------------------------ 2. synchro scan */
/* Hook: entry of 0x28498e (Tv APEX*256 -> integration lines, args r0 = Tv, r1 = exposure-timing struct
 * {+0 H clocks, +4 VD, +0xc, +0x10 s16 offset/10ns, +0x12 line step k}).  4 bytes `10 b5 0c 46` (push {r4,lr};
 * mov r4,r1) are replaced by b.w sscan_entry (64-byte line 0x284980). */
#define HOOK_AT 0x0028498eu
/* [video-fix] Creative Video sub-mode: the live capability record copy 0x01f56a58 byte 0 = exposure mode of the record
 * (0x0b P, 0x10 A, 0x11 S, 0x12 M; Creative-Video records 0x1010b..0x10112 carry byte 2 = 1). In CV-P/A the AE moves
 * Tv every frame and sscan_poll re-anchored to it, so the override would have forced 1/hz on every AE choice (exposure
 * fight). Synchro Scan now works only in Creative Video S or M. */
#define SS_CAP 0x01f56a58u
static int ss_submode_ok(void) { u8 m = p_peek8(SS_CAP); return (m == 0x11 || m == 0x12) && p_peek8(SS_CAP + 2) == 1; }
static const u8 HOOK_ORIG[4] = { 0x10, 0xb5, 0x0c, 0x46 };
static volatile u32 ss_hz;               /* hz*100, 0 = off */
static volatile i32 ss_anchor = 0x7fffffff;

static u32 fw_lines(i32 tv, u32 timing)  /* exact re-implementation of 0x28498e through the firmware's own helpers */
{
    u32 x = p_call(0x00282e7eu | 1, (u32)tv, 0, 0, 0);       /* Tv -> us*256 */
    u32 ns = (x >> 8) * 1000u + (((x & 0xffu) * 1000u) >> 8); /* == (x*1000)>>8 of the original (umull) */
    u32 n = p_call(0x00284936u | 1, ns, timing, 0, 0);
    u32 k = p_peek16(timing + 0x12);
    return n < k ? k : n;
}
u32 sscan_entry(i32 tv, u32 timing)
{
    u32 hz = ss_hz;
    if (hz && (i16)tv == (i16)ss_anchor && p_peek8(D_MODE) == 0x0d && (i16)tv < 0xa00 && ss_submode_ok()) {
        u32 q = 1000000000u / hz, r = 1000000000u % hz;
        u32 ns = q * 100u + (r * 100u) / hz;                  /* exposure in ns, 32-bit only */
        u32 n = p_call(0x00284936u | 1, ns, timing, 0, 0);    /* the firmware's ns -> lines (ceil, offset, step) */
        u32 k = p_peek16(timing + 0x12), vd = p_peek16(timing + 4), mg = p_peek16(timing + 0xc);
        if (n < k) n = k;
        if (vd > mg + k && n > vd - mg) n = vd - mg;          /* never longer than one frame (VD - 2 lines) */
        return n;
    }
    return fw_lines(tv, timing);
}
static void enc_bw(u32 from, u32 to, u8 *o)                   /* Thumb-2 B.W (T4) */
{
    i32 off = (i32)(to & ~1u) - (i32)(from + 4);
    u32 s = (off >> 24) & 1, i1 = (off >> 23) & 1, i2 = (off >> 22) & 1;
    u32 j1 = (~(i1 ^ s)) & 1, j2 = (~(i2 ^ s)) & 1;
    u32 h1 = 0xf000 | (s << 10) | ((off >> 12) & 0x3ff);
    u32 h2 = 0x9000 | (j1 << 13) | (j2 << 11) | ((off >> 1) & 0x7ff);
    o[0] = (u8)h1; o[1] = (u8)(h1 >> 8); o[2] = (u8)h2; o[3] = (u8)(h2 >> 8);
}
int sscan_set(u32 hz_x100)                /* e.g. 5030 = 1/50.30 s; valid 2400..100000 within one frame */
{
    u8 b[4];
    if (hz_x100 < 2400 || hz_x100 > 100000) return -1;
    if (p_peek8(D_MODE) != 0x0d) return -2;                  /* Creative Video only (mode code 0x0d, predicate 0x2b211e) */
    if (!ss_submode_ok()) return -3;                         /* ... and its S or M exposure mode */
    ss_anchor = (i16)p_peek16(S_TV);                         /* the camera keeps showing this standard Tv */
    ss_hz = hz_x100;
    if (same(HOOK_AT, HOOK_ORIG, 4)) { enc_bw(HOOK_AT, (u32)sscan_entry, b); p_code_patch(HOOK_AT, b, 4); }
    return 0;
}
void sscan_off(void)
{
    ss_hz = 0;
    if (!same(HOOK_AT, HOOK_ORIG, 4)) p_code_patch(HOOK_AT, HOOK_ORIG, 4);
}
/* re-anchor when the user turns the Tv dial while Synchro Scan is on (call from the slow loop) */
void sscan_poll(void) { if (ss_hz && ss_submode_ok() && (i16)p_peek16(S_TV) != (i16)ss_anchor) ss_anchor = (i16)p_peek16(S_TV); }

/* ------------------------------------------------------------------ 3. exposure compensation in M */
/* Capability record copy of the current mode at 0x01f56a58 (filled from the per-mode table 0x61f708 at mode change):
 * byte +0 = mode (0x12 = M, stills record 0x61bc18 / Creative-Video record 0x61dff8), byte +6 bit 4 = "EC available",
 * read by predicate 0x360cba; when 0 the effective-EC getter 0x360cea forces index 15 (0 EV). */
#define CAP_REC  0x01f56a58u
static int ecm_on, ecm_autoiso_only;
void ecm_set(int on, int autoiso_only) { ecm_on = on; ecm_autoiso_only = autoiso_only; }
void ecm_poll(void)                       /* ~5-10 Hz from NOVA's loop */
{
    u8 b6, want;
    if (p_peek8(CAP_REC) != 0x12) return;                    /* only the M records */
    b6 = p_peek8(CAP_REC + 6);
    want = (u8)(ecm_on && (!ecm_autoiso_only || p_peek8(S_ISO) == 0));
    if (want && !(b6 & 0x10)) {
        p_poke8(CAP_REC + 6, (u8)(b6 | 0x10));
        p_ui_call(FN_EC_SET | 1, p_peek8(S_EC), 0, 0, 0);     /* re-run the setter -> D+0x6ae / camera state */
    } else if (!want && (b6 & 0x10)) {
        p_poke8(CAP_REC + 6, (u8)(b6 & ~0x10));
        p_ui_call(FN_EC_SET | 1, p_peek8(S_EC), 0, 0, 0);
    }
}

/* ------------------------------------------------------------------ 4. Live ND (Multi Exp.) */
/* Pure RAM override of native Multiple Exposure target shot count (S_BASE + 0xff = 0x01f601c7, never touching
 * EEPROM U 0x40017). The native engine (v1.3 0x2dad54) uses Q10 dynamic running-average Auto Gain and ping-pong
 * double buffering with no hardcoded 4-frame ceiling. On exit or Live ND Off, S_BASE + 0xff is restored from U 0x40017. */
#define ME_ACTIVE_ADDR 0x01f5d4f4u       /* ST_S2 + 0x42c: 0=off, 1=shooting, 2=overlay */
#define ME_COUNT_ADDR  0x01f5d4f5u       /* ST_S2 + 0x42d: u8 shots taken so far */
#define ME_LIMIT_RAM   (S_BASE + 0xffu)  /* 0x01f601c7: RAM target shot count */
#define ME_LIMIT_U     0x00040017u       /* U-area stock setting (1..4), READ-ONLY by NOVA */
#define ME_PROMPT_SEL  0x01f5fd82u       /* u16 post-shot prompt cursor: 0=Next, 1=Retake, 2=Exit */
#if NOVA_FW == 13
#define ME_PROMPT_FLAG 0x01d78d0cu       /* u8: 1 while Next/Retake/Exit prompt is shown */
#define ME_FN_NEXT     0x00293e6cu       /* UI task: confirm Next in Multi Exp. prompt */
#define ME_FN_EXIT     0x00293ddau       /* UI task: confirm Exit & save composite */
#define ME_FN_SHUTTER  0x0021913eu       /* UI task: full-press shutter release handler */
#define ME_EVT_ARG     0x01f56280u       /* UI key-event block passed to 0x21913e */
#endif

extern u32 nova_raw_keys(void);
static const u8 ND_SHOTS[6] = { 0, 4, 8, 16, 32, 64 };
static u8 nd_applied, nd_saved_lim, nd_auto_st, nd_last_cnt, nd_auto_en;
static u32 nd_t0;
static int nd_mode;

enum { NDA_IDLE = 0, NDA_WAIT_REL, NDA_WAIT_PROMPT, NDA_WAIT_CLEAR, NDA_WAIT_SHOT, NDA_ABORT };

static void nd_restore_ram(void)
{
    if (!nd_applied) return;
    u8 orig = p_peek8(ME_LIMIT_U);
    if (orig < 1 || orig > 4) orig = nd_saved_lim;
    if (orig < 1 || orig > 4) orig = 2;
    p_poke8(ME_LIMIT_RAM, orig);
    nd_applied = 0;
}

static void nd_auto_stop(int abort_flag)
{
    nd_auto_st = abort_flag ? NDA_ABORT : NDA_IDLE;
}

void livend_set(int mode, int auto_on)
{
    nd_mode = (mode >= 0 && mode <= 5) ? mode : 0;
    nd_auto_en = auto_on ? 1 : 0;
    if (!nd_mode) { nd_auto_stop(0); nd_restore_ram(); }
    else if (!nd_auto_en) nd_auto_stop(0);
}

int livend_hud_text(char *b)
{
    if (!nd_mode || p_peek8(ME_ACTIVE_ADDR) != 1) return 0;
    u8 target = ND_SHOTS[nd_mode];
    u8 cnt = p_peek8(ME_COUNT_ADDR);
    char *p = b;
    *p++ = 'N'; *p++ = 'D';
    if (target >= 10) *p++ = (char)('0' + target / 10);
    *p++ = (char)('0' + target % 10);
    *p++ = ' ';
    if (cnt >= 10) *p++ = (char)('0' + cnt / 10);
    *p++ = (char)('0' + cnt % 10);
    *p++ = '/';
    if (target >= 10) *p++ = (char)('0' + target / 10);
    *p++ = (char)('0' + target % 10);
    if (nd_auto_st >= NDA_WAIT_PROMPT && nd_auto_st <= NDA_WAIT_SHOT) {
        *p++ = ' '; *p++ = 'A'; *p++ = 'U'; *p++ = 'T'; *p++ = 'O';
    } else if (nd_auto_st == NDA_ABORT) {
        *p++ = ' '; *p++ = 'S'; *p++ = 'T'; *p++ = 'O'; *p++ = 'P';
    }
    *p = 0;
    return 1;
}

int livend_busy(void) { return nd_mode && (p_peek8(ME_ACTIVE_ADDR) == 1 || (nd_auto_st >= NDA_WAIT_REL && nd_auto_st <= NDA_WAIT_SHOT)); }

void livend_poll(u32 now, int open)
{
    u8 act = p_peek8(ME_ACTIVE_ADDR);
    if (!nd_mode || act != 1) {
        nd_auto_stop(0);
        nd_restore_ram();
        return;
    }
    u8 target = ND_SHOTS[nd_mode];
    if (!nd_applied) {
        u8 cur = p_peek8(ME_LIMIT_RAM);
        nd_saved_lim = (cur >= 1 && cur <= 4) ? cur : 2;
        nd_applied = 1;
    }
    if (p_peek8(ME_LIMIT_RAM) != target) p_poke8(ME_LIMIT_RAM, target);

#if NOVA_FW == 13
    /* Auto shoot state machine (UI-task direct calls: bypasses fast GPIO shutter poll that clears injected K_HALF/K_FULL) */
    if (!nd_auto_en || open) {
        if (nd_auto_st != NDA_IDLE && nd_auto_st != NDA_ABORT) nd_auto_stop(0);
        return;
    }
    u8 cnt = p_peek8(ME_COUNT_ADDR);
    u32 raw = nova_raw_keys();
    u8 prompt = p_peek8(ME_PROMPT_FLAG);

    /* Any physical key press once auto-shoot is running immediately aborts and hands control back */
    if (nd_auto_st >= NDA_WAIT_PROMPT && nd_auto_st <= NDA_WAIT_SHOT && raw) {
        nd_auto_stop(1);
        return;
    }
    switch (nd_auto_st) {
    case NDA_IDLE:
        if (cnt >= 1 && cnt < target && prompt) {
            nd_last_cnt = cnt;
            nd_auto_st = NDA_WAIT_REL;
            nd_t0 = now;
        }
        break;
    case NDA_WAIT_REL:
        if (!raw && now - nd_t0 >= 80) {
            nd_auto_st = NDA_WAIT_PROMPT;
            nd_t0 = now;
        } else if (now - nd_t0 > 10000) nd_auto_stop(1);
        break;
    case NDA_WAIT_PROMPT:
        if (prompt && now - nd_t0 >= 30) {
            if (cnt >= target) {
                p_ui_call(ME_FN_EXIT | 1u, 0, 0, 0, 0);
                nd_auto_st = NDA_IDLE;
            } else {
                p_ui_call(ME_FN_NEXT | 1u, 0, 0, 0, 0);
                nd_auto_st = NDA_WAIT_CLEAR;
                nd_t0 = now;
            }
        } else if (now - nd_t0 > 4000) nd_auto_stop(1);
        break;
    case NDA_WAIT_CLEAR:
        if (!prompt && now - nd_t0 >= 120) {
            p_ui_call(ME_FN_SHUTTER | 1u, ME_EVT_ARG, 0, 0, 0);
            nd_auto_st = NDA_WAIT_SHOT;
            nd_t0 = now;
        } else if (now - nd_t0 > 5000) nd_auto_stop(1);
        break;
    case NDA_WAIT_SHOT:
        if (cnt > nd_last_cnt && prompt) {
            nd_last_cnt = cnt;
            nd_auto_st = NDA_WAIT_PROMPT;
            nd_t0 = now;
        } else if (now - nd_t0 > 65000) {
            nd_auto_stop(1);
        }
        break;
    case NDA_ABORT:
        break;
    }
#else
    (void)now; (void)open;
#endif
}
